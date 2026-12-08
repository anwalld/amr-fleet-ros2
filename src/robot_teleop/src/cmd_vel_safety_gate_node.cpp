#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <string>

#include "geometry_msgs/msg/twist.hpp"
#include "rcl_interfaces/msg/set_parameters_result.hpp"
#include "rclcpp/rclcpp.hpp"
#include "robot_interfaces/msg/safety_state.hpp"
#include "robot_interfaces_core/srv/set_control_mode.hpp"
#include "robot_interfaces_navigation/msg/health_speed_cap.hpp"
#include "robot_interfaces_navigation/msg/stamped_motion_command.hpp"
#include "robot_teleop/cmd_vel_safety.hpp"
#include "std_msgs/msg/bool.hpp"
#include "std_msgs/msg/string.hpp"
#include "std_srvs/srv/set_bool.hpp"

using namespace std::chrono_literals;

class CmdVelSafetyGateNode final : public rclcpp::Node {
 public:
  CmdVelSafetyGateNode() : Node("cmd_vel_safety_gate_node") {
    input_topic_ = declare_parameter<std::string>("input_topic", "/muxed_cmd_vel");
    stamped_input_topic_ =
        declare_parameter<std::string>("stamped_input_topic", "/muxed_cmd_vel_stamped");
    health_speed_cap_topic_ =
        declare_parameter<std::string>("health_speed_cap_topic", "/system_health/speed_cap");
    allow_untagged_twist_ = declare_parameter<bool>("allow_untagged_twist", true);
    active_motion_epoch_ = static_cast<std::uint64_t>(
        std::max<std::int64_t>(0, declare_parameter<std::int64_t>("active_motion_epoch", 0)));
    motion_cancel_pending_ = declare_parameter<bool>("motion_cancel_pending", false);
    stamped_max_age_ms_ = declare_parameter<int>("stamped_max_age_ms", 500);
    stamped_max_future_skew_ms_ = declare_parameter<int>("stamped_max_future_skew_ms", 100);
    health_recover_windows_ = static_cast<std::uint32_t>(
        std::max<int>(1, declare_parameter<int>("health_recover_windows", 5)));
    active_source_hint_ = declare_parameter<std::string>("default_source", "twist_mux");
    watchdog_timeout_ms_ = declare_parameter<int>("watchdog_timeout_ms", 500);
    dynamic_angular_limit_radps_ =
        declare_parameter<double>("dynamic_angular_limit_radps", 0.6);

    param_cb_handle_ = add_on_set_parameters_callback(
        [this](const std::vector<rclcpp::Parameter>& params) {
          rcl_interfaces::msg::SetParametersResult res;
          res.successful = true;
          for (const auto& p : params) {
            if (p.get_name() == "active_motion_epoch") {
              const std::int64_t v = p.as_int();
              if (v < 0) {
                res.successful = false;
                res.reason = "active_motion_epoch must be >= 0";
                return res;
              }
              active_motion_epoch_ = static_cast<std::uint64_t>(v);
              has_last_accepted_stamped_ = false;
            } else if (p.get_name() == "motion_cancel_pending") {
              motion_cancel_pending_ = p.as_bool();
            } else if (p.get_name() == "allow_untagged_twist") {
              allow_untagged_twist_ = p.as_bool();
            }
          }
          return res;
        });

    cmd_pub_ = create_publisher<geometry_msgs::msg::Twist>("/cmd_vel", 10);
    active_pub_ = create_publisher<std_msgs::msg::String>("/cmd_vel_mux/active_source", 10);
    estop_state_pub_ = create_publisher<std_msgs::msg::Bool>("/emergency_stop/state", 10);
    takeover_state_pub_ = create_publisher<std_msgs::msg::Bool>("/cmd_vel_mux/manual_takeover", 10);
    takeover_lock_pub_ =
        create_publisher<std_msgs::msg::Bool>("/cmd_vel_mux/manual_takeover_lock", 10);

    cmd_sub_ = create_subscription<geometry_msgs::msg::Twist>(
        input_topic_, 10, [this](geometry_msgs::msg::Twist::SharedPtr msg) {
          last_twist_ = *msg;
          last_stamp_ = now();
          received_ = true;
        });
    stamped_cmd_sub_ =
        create_subscription<robot_interfaces_navigation::msg::StampedMotionCommand>(
            stamped_input_topic_, 10,
            [this](robot_interfaces_navigation::msg::StampedMotionCommand::SharedPtr msg) {
              last_stamped_cmd_ = *msg;
              last_stamped_rx_ = now();
              stamped_received_ = true;
            });
    health_cap_sub_ = create_subscription<robot_interfaces_navigation::msg::HealthSpeedCap>(
        health_speed_cap_topic_, rclcpp::QoS(10).reliable().transient_local(),
        [this](robot_interfaces_navigation::msg::HealthSpeedCap::SharedPtr msg) {
          robot_teleop::HealthSpeedCapInput input;
          input.monitor_generation = msg->monitor_generation;
          input.monitor_instance_id = msg->monitor_instance_id;
          input.msg_seq = msg->msg_seq;
          input.valid_until_mono_ns = msg->valid_until_mono_ns;
          input.max_linear_mps = msg->max_linear_mps;
          input.max_angular_radps = msg->max_angular_radps;
          input.stop_new_dispatch = msg->stop_new_dispatch;
          input.telemetry_stale = msg->telemetry_stale;
          input.healthy = msg->healthy;
          input.runq_sample_mono_ns = msg->runq_sample_mono_ns;
          input.net_sample_mono_ns = msg->net_sample_mono_ns;
          robot_teleop::UpdateLatchedHealthSpeedCap(
              health_latch_, &input, SteadyMonoNs(), health_recover_windows_);
        });
    takeover_sub_ = create_subscription<std_msgs::msg::Bool>(
        "/manual_takeover/state", 10,
        [this](std_msgs::msg::Bool::SharedPtr msg) {
          if (msg->data && !manual_takeover_) {
            active_motion_epoch_ = 0U;
            has_last_accepted_stamped_ = false;
          }
          manual_takeover_ = msg->data;
        });
    safety_sub_ = create_subscription<robot_interfaces::msg::SafetyState>(
        "/safety_state", 10, [this](robot_interfaces::msg::SafetyState::SharedPtr msg) {
          runtime_safety_stop_ = msg->safety_stop;
          dynamic_speed_limit_mps_ = msg->effective_speed_limit_mps;
        });

    v2_set_source_srv_ = create_service<robot_interfaces_core::srv::SetControlMode>(
        "/v2/set_cmd_source",
        [this](const std::shared_ptr<robot_interfaces_core::srv::SetControlMode::Request> request,
               std::shared_ptr<robot_interfaces_core::srv::SetControlMode::Response> response) {
          SetSourceHint(request, response);
        });
    enable_estop_srv_ = create_service<std_srvs::srv::SetBool>(
        "/enable_emergency_stop",
        [this](const std::shared_ptr<std_srvs::srv::SetBool::Request> request,
               std::shared_ptr<std_srvs::srv::SetBool::Response> response) {
          SetEmergencyStop(request, response, true);
        });
    clear_estop_srv_ = create_service<std_srvs::srv::SetBool>(
        "/clear_emergency_stop",
        [this](const std::shared_ptr<std_srvs::srv::SetBool::Request> request,
               std::shared_ptr<std_srvs::srv::SetBool::Response> response) {
          SetEmergencyStop(request, response, false);
        });

    last_stamp_ = now();
    timer_ = create_wall_timer(50ms, [this]() { Tick(); });
  }

 private:
  template <typename RequestT, typename ResponseT>
  void SetSourceHint(const std::shared_ptr<RequestT>& request, const std::shared_ptr<ResponseT>& response) {
    if (request->mode != "nav2" && request->mode != "tracking" && request->mode != "teleop" &&
        request->mode != "twist_mux") {
      response->success = false;
      response->message = "unknown cmd source: " + request->mode;
      return;
    }
    active_source_hint_ = request->mode;
    response->success = true;
    response->message =
        "cmd source hint set to " + active_source_hint_ + "; twist_mux still arbitrates by priority";
  }

  void SetEmergencyStop(
      const std::shared_ptr<std_srvs::srv::SetBool::Request> request,
      std::shared_ptr<std_srvs::srv::SetBool::Response> response, const bool target_state) {
    if (target_state) {
      if (request->data && !emergency_stop_) {
        active_motion_epoch_ = 0U;
        has_last_accepted_stamped_ = false;
      }
      emergency_stop_ = request->data;
    } else if (request->data) {
      emergency_stop_ = false;
    }
    response->success = true;
    response->message = emergency_stop_ ? "emergency stop active" : "emergency stop cleared";
  }

  static std::int64_t SteadyMonoNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  std::int64_t CurrentMotionDomainNowNs(std::uint8_t& domain_out) const {
    if (get_parameter("use_sim_time").as_bool()) {
      domain_out = static_cast<std::uint8_t>(robot_teleop::MotionClockDomain::kRosSimTime);
      return now().nanoseconds();
    }
    domain_out = static_cast<std::uint8_t>(robot_teleop::MotionClockDomain::kMonotonic);
    return SteadyMonoNs();
  }

  double EffectiveLinearLimit() const {
    const double dyn = dynamic_speed_limit_mps_;
    const double hlth = health_latch_.latched ? health_latch_.latched_linear_mps : 0.0;
    if (dyn > 0.0 && hlth > 0.0) {
      return std::min(dyn, hlth);
    }
    return dyn > 0.0 ? dyn : hlth;
  }

  double EffectiveAngularLimit() const {
    const double dyn = dynamic_angular_limit_radps_;
    const double hlth = health_latch_.latched ? health_latch_.latched_angular_radps : 0.0;
    if (dyn > 0.0 && hlth > 0.0) {
      return std::min(dyn, hlth);
    }
    return dyn > 0.0 ? dyn : hlth;
  }

  bool WatchdogExpired() const {
    if (!received_) {
      return true;
    }
    const auto age_ms = (now() - last_stamp_).nanoseconds() / 1000000;
    return age_ms > watchdog_timeout_ms_;
  }

  void PublishState() {
    std_msgs::msg::String active_msg;
    const std::string state_hint =
        active_source_hint_ == "twist_mux" ? "twist_mux" : "twist_mux:" + active_source_hint_;
    active_msg.data = robot_teleop::DescribeCommandState(
        emergency_stop_, runtime_safety_stop_, manual_takeover_, state_hint);
    active_pub_->publish(active_msg);

    std_msgs::msg::Bool estop_msg;
    estop_msg.data = emergency_stop_;
    estop_state_pub_->publish(estop_msg);

    std_msgs::msg::Bool takeover_msg;
    takeover_msg.data = manual_takeover_;
    takeover_state_pub_->publish(takeover_msg);
    takeover_lock_pub_->publish(takeover_msg);
  }

  void Tick() {
    PublishState();
    robot_teleop::UpdateLatchedHealthSpeedCap(
        health_latch_, nullptr, SteadyMonoNs(), health_recover_windows_);

    const double linear_limit = EffectiveLinearLimit();
    const double angular_limit = EffectiveAngularLimit();

    if (!manual_takeover_ && (stamped_received_ || !allow_untagged_twist_)) {
      if (!stamped_received_) {
        cmd_pub_->publish(robot_teleop::MakeZeroTwist());
        return;
      }
      robot_teleop::StampedMotionCommandInput stamped_in;
      stamped_in.motion_epoch = last_stamped_cmd_.motion_epoch;
      stamped_in.stamp_ns = last_stamped_cmd_.stamp_ns;
      stamped_in.clock_domain = last_stamped_cmd_.clock_domain;
      stamped_in.source_id = last_stamped_cmd_.source_id;
      stamped_in.twist = last_stamped_cmd_.twist;

      robot_teleop::StampedMotionEvalConfig cfg;
      cfg.active_motion_epoch = active_motion_epoch_;
      cfg.now_ns = CurrentMotionDomainNowNs(cfg.expected_clock_domain);
      cfg.max_age_ns = static_cast<std::int64_t>(stamped_max_age_ms_) * 1000000LL;
      cfg.max_future_skew_ns =
          static_cast<std::int64_t>(stamped_max_future_skew_ms_) * 1000000LL;
      cfg.last_accepted_stamp_ns = last_accepted_stamped_ns_;
      cfg.has_last_accepted_stamp = has_last_accepted_stamped_;
      cfg.cancel_pending = motion_cancel_pending_;

      const auto eval = robot_teleop::EvaluateStampedMotionCommand(stamped_in, cfg);
      if (!eval.accepted) {
        cmd_pub_->publish(robot_teleop::MakeZeroTwist());
        return;
      }
      last_accepted_stamped_ns_ = stamped_in.stamp_ns;
      has_last_accepted_stamped_ = true;

      robot_teleop::CmdVelSafetyGateRequest gate_request;
      gate_request.input_twist = eval.output_twist;
      gate_request.emergency_stop = emergency_stop_;
      gate_request.runtime_safety_stop = runtime_safety_stop_;
      gate_request.input_available = true;
      gate_request.input_fresh = true;
      gate_request.dynamic_speed_limit_mps = linear_limit;
      gate_request.dynamic_angular_limit_radps = angular_limit;
      const auto gate_decision = robot_teleop::EvaluateCmdVelSafetyGate(gate_request);
      cmd_pub_->publish(gate_decision.output_twist);
      return;
    }

    robot_teleop::CmdVelSafetyGateRequest gate_request;
    gate_request.input_twist = received_ ? last_twist_ : robot_teleop::MakeZeroTwist();
    gate_request.emergency_stop = emergency_stop_;
    gate_request.runtime_safety_stop = runtime_safety_stop_;
    gate_request.input_available = received_;
    gate_request.input_fresh = !WatchdogExpired();
    gate_request.dynamic_speed_limit_mps = linear_limit;
    gate_request.dynamic_angular_limit_radps = angular_limit;
    const auto gate_decision = robot_teleop::EvaluateCmdVelSafetyGate(gate_request);

    if (gate_decision.stop_reason == robot_teleop::CmdVelStopReason::kInputUnavailable) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 2000,
                           "no muxed cmd_vel received on '%s'; publishing zero twist",
                           input_topic_.c_str());
    } else if (gate_decision.stop_reason == robot_teleop::CmdVelStopReason::kInputStale) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 2000,
                           "muxed cmd_vel on '%s' watchdog expired; publishing zero twist",
                           input_topic_.c_str());
    }
    cmd_pub_->publish(gate_decision.output_twist);
  }

  std::string input_topic_;
  std::string stamped_input_topic_;
  std::string health_speed_cap_topic_;
  bool allow_untagged_twist_ = true;
  std::uint64_t active_motion_epoch_ = 0U;
  bool motion_cancel_pending_ = false;
  int stamped_max_age_ms_ = 500;
  int stamped_max_future_skew_ms_ = 100;
  std::uint32_t health_recover_windows_ = 5U;
  std::string active_source_hint_;
  int watchdog_timeout_ms_;
  bool emergency_stop_ = false;
  bool manual_takeover_ = false;
  bool runtime_safety_stop_ = false;
  bool received_ = false;
  bool stamped_received_ = false;
  bool has_last_accepted_stamped_ = false;
  std::int64_t last_accepted_stamped_ns_ = 0;
  double dynamic_speed_limit_mps_ = 0.0;
  double dynamic_angular_limit_radps_ = 0.6;
  rclcpp::Time last_stamp_;
  rclcpp::Time last_stamped_rx_;
  geometry_msgs::msg::Twist last_twist_;
  robot_interfaces_navigation::msg::StampedMotionCommand last_stamped_cmd_;
  robot_teleop::LatchedHealthSpeedCapState health_latch_;
  rclcpp::node_interfaces::OnSetParametersCallbackHandle::SharedPtr param_cb_handle_;
  rclcpp::Subscription<geometry_msgs::msg::Twist>::SharedPtr cmd_sub_;
  rclcpp::Subscription<robot_interfaces_navigation::msg::StampedMotionCommand>::SharedPtr
      stamped_cmd_sub_;
  rclcpp::Subscription<robot_interfaces_navigation::msg::HealthSpeedCap>::SharedPtr
      health_cap_sub_;
  rclcpp::Subscription<std_msgs::msg::Bool>::SharedPtr takeover_sub_;
  rclcpp::Subscription<robot_interfaces::msg::SafetyState>::SharedPtr safety_sub_;
  rclcpp::Publisher<geometry_msgs::msg::Twist>::SharedPtr cmd_pub_;
  rclcpp::Publisher<std_msgs::msg::String>::SharedPtr active_pub_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr estop_state_pub_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr takeover_state_pub_;
  rclcpp::Publisher<std_msgs::msg::Bool>::SharedPtr takeover_lock_pub_;
  rclcpp::Service<robot_interfaces_core::srv::SetControlMode>::SharedPtr v2_set_source_srv_;
  rclcpp::Service<std_srvs::srv::SetBool>::SharedPtr enable_estop_srv_;
  rclcpp::Service<std_srvs::srv::SetBool>::SharedPtr clear_estop_srv_;
  rclcpp::TimerBase::SharedPtr timer_;
};

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<CmdVelSafetyGateNode>());
  rclcpp::shutdown();
  return 0;
}
