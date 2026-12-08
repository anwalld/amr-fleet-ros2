#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <sstream>
#include <string>
#include <unistd.h>
#include <vector>

#include "diagnostic_msgs/msg/diagnostic_status.hpp"
#include "diagnostic_msgs/msg/key_value.hpp"
#include "diagnostic_updater/diagnostic_updater.hpp"
#include "nav_msgs/msg/odometry.hpp"
#include "rclcpp/rclcpp.hpp"
#include "robot_interfaces/msg/chassis_state.hpp"
#include "robot_interfaces/msg/robot_state.hpp"
#include "robot_interfaces_navigation/msg/health_speed_cap.hpp"
#include "robot_utils/edge_telemetry_reader.hpp"
#include "sensor_msgs/msg/imu.hpp"
#include "sensor_msgs/msg/laser_scan.hpp"
#include "std_msgs/msg/bool.hpp"

using namespace std::chrono_literals;

namespace {

diagnostic_msgs::msg::KeyValue MakeKeyValue(const std::string& key, const std::string& value) {
  diagnostic_msgs::msg::KeyValue item;
  item.key = key;
  item.value = value;
  return item;
}

std::string BoolString(const bool value) { return value ? "true" : "false"; }

}  // namespace

class SystemMonitorNode final : public rclcpp::Node {
 public:
  SystemMonitorNode() : Node("system_monitor_node"), diagnostics_(this) {
    stale_timeout_ms_ = declare_parameter<int>("stale_timeout_ms", 1000);
    low_battery_voltage_ = declare_parameter<double>("low_battery_voltage", 22.0);
    critical_battery_voltage_ = declare_parameter<double>("critical_battery_voltage", 20.0);
    publish_period_ms_ = declare_parameter<int>("publish_period_ms", 200);
    edge_telemetry_shm_path_ = declare_parameter<std::string>("edge_telemetry_shm_path", "");
    monitor_generation_state_path_ =
        declare_parameter<std::string>("monitor_generation_state_path", "");
    robot_utils::EdgeHealthConfig edge_cfg;
    edge_cfg.telemetry_max_age_ms = declare_parameter<int>("telemetry_max_age_ms", 2500);
    edge_cfg.active_nic_name = declare_parameter<std::string>("active_nic_name", "");
    edge_cfg.runqlat_p99_warn_us = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("runqlat_p99_warn_us", 5000)));
    edge_cfg.net_rtt_warn_us = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("net_rtt_warn_us", 20000)));
    edge_cfg.net_retrans_warn_ppm = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("net_retrans_warn_ppm", 10000)));
    edge_cfg.evict_windows = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("evict_windows", 3)));
    edge_cfg.recover_windows = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("recover_windows", 5)));
    edge_cfg.degraded_max_linear_mps =
        declare_parameter<double>("degraded_max_linear_mps", 0.15);
    edge_cfg.degraded_max_angular_radps =
        declare_parameter<double>("degraded_max_angular_radps", 0.30);
    edge_cfg.cap_ttl_ms = declare_parameter<int>("health_cap_ttl_ms", 1500);
    health_cap_ttl_ms_ = edge_cfg.cap_ttl_ms;

    if (!edge_telemetry_shm_path_.empty()) {
      edge_reader_ = std::make_unique<robot_utils::EdgeTelemetryReader>(edge_telemetry_shm_path_);
      edge_evaluator_ = std::make_unique<robot_utils::EdgeTelemetryHealthEvaluator>(edge_cfg);
      if (monitor_generation_state_path_.empty()) {
        const char* home = std::getenv("HOME");
        if (home != nullptr && home[0] != '\0') {
          monitor_generation_state_path_ =
              std::string(home) + "/.robot_system_monitor_generation";
        }
      }
      const auto gen_res =
          robot_utils::LoadAndIncrementMonitorGenerationStrict(monitor_generation_state_path_);
      if (!gen_res.ok) {
        monitor_generation_ = 0U;
        monitor_generation_error_ = gen_res.error;
        RCLCPP_ERROR(get_logger(),
                     "failed to persist monitor_generation at '%s': %s; suppressing "
                     "/system_health/speed_cap publication (fail-closed)",
                     monitor_generation_state_path_.c_str(), gen_res.error.c_str());
      } else {
        monitor_generation_ = gen_res.generation;
        monitor_instance_id_ =
            "sysmon-" + std::to_string(::getpid()) + "-g" + std::to_string(monitor_generation_);
      }
    }

    diagnostics_.setHardwareID("robot");
    diagnostics_.setPeriod(static_cast<double>(std::max(50, publish_period_ms_)) / 1000.0);
    diagnostics_.add("system/chassis", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
      FillDiagnosticStatus(CheckChassis(), stat);
    });
    diagnostics_.add("system/battery", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
      FillDiagnosticStatus(CheckBattery(), stat);
    });
    diagnostics_.add(
        "system/emergency_stop", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
          FillDiagnosticStatus(CheckEmergencyStop(), stat);
        });
    diagnostics_.add("system/scan", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
      FillDiagnosticStatus(CheckTopicFreshness("system/scan", scan_seen_, scan_stamp_), stat);
    });
    diagnostics_.add("system/imu", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
      FillDiagnosticStatus(CheckTopicFreshness("system/imu", imu_seen_, imu_stamp_), stat);
    });
    diagnostics_.add("system/odom", [this](diagnostic_updater::DiagnosticStatusWrapper& stat) {
      FillDiagnosticStatus(CheckTopicFreshness("system/odom", odom_seen_, odom_stamp_), stat);
    });
    health_pub_ = create_publisher<robot_interfaces::msg::RobotState>("/system_health", 10);
    health_speed_cap_pub_ =
        create_publisher<robot_interfaces_navigation::msg::HealthSpeedCap>(
            "/system_health/speed_cap", rclcpp::QoS(10).reliable().transient_local());

    chassis_sub_ = create_subscription<robot_interfaces::msg::ChassisState>(
        "/chassis/state", 10, [this](robot_interfaces::msg::ChassisState::SharedPtr msg) {
          chassis_state_ = *msg;
          chassis_seen_ = true;
          chassis_stamp_ = now();
        });
    emergency_sub_ = create_subscription<std_msgs::msg::Bool>(
        "/emergency_stop/state", 10, [this](std_msgs::msg::Bool::SharedPtr msg) {
          emergency_stop_ = msg->data;
          emergency_seen_ = true;
          emergency_stamp_ = now();
        });
    scan_sub_ = create_subscription<sensor_msgs::msg::LaserScan>(
        "/scan", 10, [this](sensor_msgs::msg::LaserScan::SharedPtr) {
          scan_seen_ = true;
          scan_stamp_ = now();
        });
    imu_sub_ = create_subscription<sensor_msgs::msg::Imu>(
        "/imu/data", 10, [this](sensor_msgs::msg::Imu::SharedPtr) {
          imu_seen_ = true;
          imu_stamp_ = now();
        });
    odom_sub_ = create_subscription<nav_msgs::msg::Odometry>(
        "/odom", 10, [this](nav_msgs::msg::Odometry::SharedPtr) {
          odom_seen_ = true;
          odom_stamp_ = now();
        });

    const auto period = std::chrono::milliseconds(std::max(50, publish_period_ms_));
    timer_ = create_wall_timer(period, [this]() { PublishHealth(); });
  }

 private:
  bool IsFresh(const bool seen, const rclcpp::Time& stamp) const {
    if (!seen) {
      return false;
    }
    return ((now() - stamp).nanoseconds() / 1000000) <= stale_timeout_ms_;
  }

  diagnostic_msgs::msg::DiagnosticStatus MakeStatus(
      const std::string& name, const uint8_t level, const std::string& message,
      const std::vector<diagnostic_msgs::msg::KeyValue>& values = {}) const {
    diagnostic_msgs::msg::DiagnosticStatus status;
    status.name = name;
    status.hardware_id = "robot";
    status.level = level;
    status.message = message;
    status.values = values;
    return status;
  }

  diagnostic_msgs::msg::DiagnosticStatus CheckChassis() const {
    if (!IsFresh(chassis_seen_, chassis_stamp_)) {
      return MakeStatus(
          "system/chassis", diagnostic_msgs::msg::DiagnosticStatus::ERROR,
          "chassis state timeout");
    }
    const auto level = chassis_state_.connected ? diagnostic_msgs::msg::DiagnosticStatus::OK
                                                : diagnostic_msgs::msg::DiagnosticStatus::ERROR;
    return MakeStatus(
        "system/chassis", level, chassis_state_.connected ? "connected" : "disconnected",
        {
            MakeKeyValue("backend", chassis_state_.backend),
            MakeKeyValue("connected", BoolString(chassis_state_.connected)),
            MakeKeyValue("status", chassis_state_.status),
        });
  }

  diagnostic_msgs::msg::DiagnosticStatus CheckBattery() const {
    if (!IsFresh(chassis_seen_, chassis_stamp_)) {
      return MakeStatus(
          "system/battery", diagnostic_msgs::msg::DiagnosticStatus::STALE,
          "battery unavailable");
    }
    uint8_t level = diagnostic_msgs::msg::DiagnosticStatus::OK;
    std::string message = "battery normal";
    if (chassis_state_.battery_voltage <= critical_battery_voltage_) {
      level = diagnostic_msgs::msg::DiagnosticStatus::ERROR;
      message = "battery critical";
    } else if (chassis_state_.battery_voltage <= low_battery_voltage_) {
      level = diagnostic_msgs::msg::DiagnosticStatus::WARN;
      message = "battery low";
    }
    return MakeStatus(
        "system/battery", level, message,
        {MakeKeyValue("voltage", std::to_string(chassis_state_.battery_voltage))});
  }

  diagnostic_msgs::msg::DiagnosticStatus CheckEmergencyStop() const {
    if (!IsFresh(emergency_seen_, emergency_stamp_)) {
      return MakeStatus(
          "system/emergency_stop", diagnostic_msgs::msg::DiagnosticStatus::STALE,
          "emergency stop state timeout");
    }
    const auto level = emergency_stop_ ? diagnostic_msgs::msg::DiagnosticStatus::WARN
                                       : diagnostic_msgs::msg::DiagnosticStatus::OK;
    return MakeStatus(
        "system/emergency_stop", level, emergency_stop_ ? "emergency stop active" : "clear",
        {MakeKeyValue("active", BoolString(emergency_stop_))});
  }

  diagnostic_msgs::msg::DiagnosticStatus CheckTopicFreshness(
      const std::string& name, const bool seen, const rclcpp::Time& stamp) const {
    const bool fresh = IsFresh(seen, stamp);
    return MakeStatus(
        name, fresh ? diagnostic_msgs::msg::DiagnosticStatus::OK
                    : diagnostic_msgs::msg::DiagnosticStatus::STALE,
        fresh ? "fresh" : "stale");
  }

  std::vector<diagnostic_msgs::msg::DiagnosticStatus> BuildStatuses() const {
    return {
        CheckChassis(),
        CheckBattery(),
        CheckEmergencyStop(),
        CheckTopicFreshness("system/scan", scan_seen_, scan_stamp_),
        CheckTopicFreshness("system/imu", imu_seen_, imu_stamp_),
        CheckTopicFreshness("system/odom", odom_seen_, odom_stamp_),
    };
  }

  void FillDiagnosticStatus(
      const diagnostic_msgs::msg::DiagnosticStatus& status,
      diagnostic_updater::DiagnosticStatusWrapper& wrapper) const {
    wrapper.summary(status.level, status.message);
    for (const auto& value : status.values) {
      wrapper.add(value.key, value.value);
    }
  }

  void PublishHealth() {
    const auto statuses = BuildStatuses();

    uint8_t worst_level = diagnostic_msgs::msg::DiagnosticStatus::OK;
    std::vector<std::string> issues;
    for (const auto& status : statuses) {
      worst_level = std::max(worst_level, status.level);
      if (status.level != diagnostic_msgs::msg::DiagnosticStatus::OK) {
        issues.push_back(status.name + "=" + status.message);
      }
    }

    robot_interfaces::msg::RobotState health;
    health.header.stamp = now();
    health.previous_state = previous_state_;
    health.active_goal_id = "";
    health.recoverable = worst_level != diagnostic_msgs::msg::DiagnosticStatus::ERROR;
    if (worst_level == diagnostic_msgs::msg::DiagnosticStatus::OK) {
      health.state = "OK";
      health.message = "all monitored systems nominal";
    } else if (worst_level == diagnostic_msgs::msg::DiagnosticStatus::WARN) {
      health.state = "WARN";
      health.message = JoinIssues(issues);
    } else {
      health.state = "ERROR";
      health.message = JoinIssues(issues);
    }
    previous_state_ = health.state;

    health_pub_->publish(health);
    PublishEdgeHealthSpeedCap();
    diagnostics_.force_update();
  }

  void PublishEdgeHealthSpeedCap() {
    if (!edge_reader_ || !edge_evaluator_ || monitor_generation_ == 0U) {
      return;
    }
    const std::int64_t now_mono_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(
                                         std::chrono::steady_clock::now().time_since_epoch())
                                         .count();
    const auto read_res = edge_reader_->Read();
    const auto eval = edge_evaluator_->Evaluate(read_res, now_mono_ns);

    robot_interfaces_navigation::msg::HealthSpeedCap cap;
    cap.monitor_generation = monitor_generation_;
    cap.monitor_instance_id = monitor_instance_id_;
    cap.msg_seq = ++health_cap_msg_seq_;
    cap.valid_until_mono_ns = now_mono_ns + health_cap_ttl_ms_ * 1000000LL;
    cap.max_linear_mps = eval.max_linear_mps;
    cap.max_angular_radps = eval.max_angular_radps;
    cap.stop_new_dispatch = eval.stop_new_dispatch;
    cap.telemetry_stale = eval.telemetry_stale;
    cap.healthy = eval.healthy;
    cap.runq_sample_mono_ns = eval.runq_sample_mono_ns;
    cap.net_sample_mono_ns = eval.net_sample_mono_ns;
    cap.reason = eval.reason;
    health_speed_cap_pub_->publish(cap);
  }

  std::string JoinIssues(const std::vector<std::string>& issues) const {
    std::ostringstream out;
    for (std::size_t i = 0; i < issues.size(); ++i) {
      if (i > 0) {
        out << "; ";
      }
      out << issues[i];
    }
    return out.str();
  }

  int stale_timeout_ms_ = 1000;
  double low_battery_voltage_ = 22.0;
  double critical_battery_voltage_ = 20.0;
  int publish_period_ms_ = 200;
  std::string edge_telemetry_shm_path_;
  std::string monitor_generation_state_path_;
  std::int64_t health_cap_ttl_ms_ = 1500;
  std::uint64_t monitor_generation_ = 0U;
  std::uint64_t health_cap_msg_seq_ = 0U;
  std::string monitor_instance_id_;
  std::string monitor_generation_error_;
  std::unique_ptr<robot_utils::EdgeTelemetryReader> edge_reader_;
  std::unique_ptr<robot_utils::EdgeTelemetryHealthEvaluator> edge_evaluator_;
  bool chassis_seen_ = false;
  bool emergency_seen_ = false;
  bool scan_seen_ = false;
  bool imu_seen_ = false;
  bool odom_seen_ = false;
  bool emergency_stop_ = false;
  std::string previous_state_ = "UNKNOWN";
  robot_interfaces::msg::ChassisState chassis_state_;
  rclcpp::Time chassis_stamp_{0, 0, RCL_ROS_TIME};
  rclcpp::Time emergency_stamp_{0, 0, RCL_ROS_TIME};
  rclcpp::Time scan_stamp_{0, 0, RCL_ROS_TIME};
  rclcpp::Time imu_stamp_{0, 0, RCL_ROS_TIME};
  rclcpp::Time odom_stamp_{0, 0, RCL_ROS_TIME};
  diagnostic_updater::Updater diagnostics_;
  rclcpp::Publisher<robot_interfaces::msg::RobotState>::SharedPtr health_pub_;
  rclcpp::Publisher<robot_interfaces_navigation::msg::HealthSpeedCap>::SharedPtr
      health_speed_cap_pub_;
  rclcpp::Subscription<robot_interfaces::msg::ChassisState>::SharedPtr chassis_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr emergency_sub_;
  rclcpp::Subscription<sensor_msgs::msg::LaserScan>::SharedPtr scan_sub_;
  rclcpp::Subscription<sensor_msgs::msg::Imu>::SharedPtr imu_sub_;
  rclcpp::Subscription<nav_msgs::msg::Odometry>::SharedPtr odom_sub_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<SystemMonitorNode>());
  rclcpp::shutdown();
  return 0;
}
