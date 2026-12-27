#include <chrono>
#include <deque>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "gtest/gtest.h"
#include "hardware_interface/hardware_info.hpp"
#include "hardware_interface/types/hardware_component_interface_params.hpp"
#include "rclcpp/rclcpp.hpp"
#include "robot_hardware/chassis_hardware_interface.hpp"

namespace robot_hardware {
namespace {

hardware_interface::InterfaceInfo MakeInterface(const std::string& name) {
  hardware_interface::InterfaceInfo interface_info{};
  interface_info.name = name;
  return interface_info;
}

hardware_interface::ComponentInfo MakeWheelJoint(const std::string& name) {
  hardware_interface::ComponentInfo joint{};
  joint.name = name;
  joint.type = "joint";
  joint.command_interfaces.push_back(MakeInterface("velocity"));
  joint.state_interfaces.push_back(MakeInterface("position"));
  joint.state_interfaces.push_back(MakeInterface("velocity"));
  return joint;
}

hardware_interface::HardwareComponentInterfaceParams MakeParams(
    const std::optional<std::string>& chassis_type = std::nullopt) {
  hardware_interface::HardwareComponentInterfaceParams params;
  auto& info = params.hardware_info;
  info.name = "MobileBaseSystem";
  info.type = "system";
  info.hardware_plugin_name = "robot_hardware/ChassisHardwareInterface";
  info.rw_rate = 50;
  info.is_async = false;
  info.thread_priority = 0;
  info.hardware_parameters["backend"] = "mock";
  info.hardware_parameters["wheel_diameter_m"] = "0.15";
  info.hardware_parameters["wheel_base_m"] = "0.42";
  info.hardware_parameters["track_width_m"] = "0.43";
  info.hardware_parameters["calibration_profile"] = "nominal_reference";
  info.hardware_parameters["left_encoder_scale"] = "1.0";
  info.hardware_parameters["right_encoder_scale"] = "1.0";
  info.hardware_parameters["left_direction_sign"] = "1";
  info.hardware_parameters["right_direction_sign"] = "1";
  if (chassis_type.has_value()) {
    info.hardware_parameters["chassis_type"] = *chassis_type;
  }
  info.joints.push_back(MakeWheelJoint("left_wheel_joint"));
  info.joints.push_back(MakeWheelJoint("right_wheel_joint"));
  return params;
}

class ChassisHardwareInterfaceTest : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    if (!rclcpp::ok()) {
      int argc = 0;
      rclcpp::init(argc, nullptr);
    }
  }

  static void TearDownTestSuite() {
    if (rclcpp::ok()) {
      rclcpp::shutdown();
    }
  }
};

TEST_F(ChassisHardwareInterfaceTest, OnInit_MissingChassisType_UsesDiffDriveDefault) {
  ChassisHardwareInterface hardware;

  EXPECT_EQ(hardware.on_init(MakeParams()), hardware_interface::CallbackReturn::SUCCESS);
}

TEST_F(ChassisHardwareInterfaceTest, OnInit_ExplicitDiffDrive_Succeeds) {
  ChassisHardwareInterface hardware;

  EXPECT_EQ(
      hardware.on_init(MakeParams("diff_drive")), hardware_interface::CallbackReturn::SUCCESS);
}

class InvalidHardwareParameterTest
    : public ChassisHardwareInterfaceTest,
      public ::testing::WithParamInterface<std::pair<std::string, std::string>> {};

TEST_P(InvalidHardwareParameterTest, OnInit_InvalidParameter_ReturnsError) {
  ChassisHardwareInterface hardware;
  auto params = MakeParams("diff_drive");
  params.hardware_info.hardware_parameters[GetParam().first] = GetParam().second;

  EXPECT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::ERROR);
}

INSTANTIATE_TEST_SUITE_P(
    InvalidParameters, InvalidHardwareParameterTest,
    ::testing::Values(
        std::pair<std::string, std::string>{"serial_baud", "115200junk"},
        std::pair<std::string, std::string>{"udp_port", "9000.5"},
        std::pair<std::string, std::string>{"wheel_diameter_m", "0"},
        std::pair<std::string, std::string>{"wheel_base_m", "-0.42"},
        std::pair<std::string, std::string>{"track_width_m", "nan"},
        std::pair<std::string, std::string>{"left_encoder_scale", "1.0junk"},
        std::pair<std::string, std::string>{"right_encoder_scale", "-1"},
        std::pair<std::string, std::string>{"left_direction_sign", "0"},
        std::pair<std::string, std::string>{"left_direction_sign", "not-an-int"},
        std::pair<std::string, std::string>{"right_direction_sign", "2"},
        std::pair<std::string, std::string>{"left_direction_sign", "-1"},
        std::pair<std::string, std::string>{"io_timeout_ms", "0"},
        std::pair<std::string, std::string>{"odom_fault_timeout_ms", "100"},
        std::pair<std::string, std::string>{"calibration_profile", ""}));

class UnsupportedChassisTypeTest
    : public ChassisHardwareInterfaceTest,
      public ::testing::WithParamInterface<std::string> {};

TEST_P(UnsupportedChassisTypeTest, OnInit_UnsupportedType_ReturnsError) {
  ChassisHardwareInterface hardware;

  EXPECT_EQ(hardware.on_init(MakeParams(GetParam())), hardware_interface::CallbackReturn::ERROR);
}

INSTANTIATE_TEST_SUITE_P(
    UnsupportedTypes, UnsupportedChassisTypeTest,
    ::testing::Values(
        "mecanum", "omni", "ackermann", "acker", "four_ws4wd", "4ws4wd",
        "four_wheel_steer", "unsupported", "Diff_Drive", " diff_drive", "diff_drive ", ""));

TEST_F(ChassisHardwareInterfaceTest, OnInit_MissingWheelJoint_ReturnsError) {
  ChassisHardwareInterface hardware;
  auto params = MakeParams("diff_drive");
  params.hardware_info.joints.pop_back();

  EXPECT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::ERROR);
}

TEST_F(ChassisHardwareInterfaceTest, OnInit_ReversedWheelJointOrder_ReturnsError) {
  ChassisHardwareInterface hardware;
  auto params = MakeParams("diff_drive");
  std::swap(params.hardware_info.joints[0], params.hardware_info.joints[1]);

  EXPECT_EQ(hardware.on_init(params), hardware_interface::CallbackReturn::ERROR);
}

class ScriptedHardwareBackend final : public ChassisBackend {
 public:
  explicit ScriptedHardwareBackend(std::deque<std::string> reads) : reads_(std::move(reads)) {}

  std::string Name() const override { return "scripted"; }
  bool Open(std::string*) override {
    open_ = true;
    return true;
  }
  void Close() override { open_ = false; }
  bool IsOpen() const override { return open_; }
  bool WriteCommand(const ChassisCommand&, std::string*) override { return open_; }
  std::optional<std::string> Read(std::string*) override {
    if (reads_.empty()) {
      return std::nullopt;
    }
    auto next = reads_.front();
    reads_.pop_front();
    return next;
  }

 private:
  bool open_ = false;
  std::deque<std::string> reads_;
};

TEST_F(ChassisHardwareInterfaceTest, Read_TimeoutFreezesPositionAndPersistentLossRequiresReactivation) {
  ChassisHardwareInterface hardware;
  ASSERT_EQ(hardware.on_init(MakeParams("diff_drive")), hardware_interface::CallbackReturn::SUCCESS);

  auto now = std::chrono::steady_clock::time_point(std::chrono::milliseconds(1000));
  ChassisSystemAdapterConfig config;
  config.odom_timeout_ms = 500;
  config.odom_fault_timeout_ms = 2000;
  auto backend = std::make_unique<ScriptedHardwareBackend>(std::deque<std::string>{
      "ODOM 0 0 0 1.0 0.0 24.0\n",
      "ODOM 0.02 0 0 1.0 0.0 24.0\n",
      "STATE running 24.0\n",
      "ODOM 0.1 0 0 1.0 0.0 24.0\n",
      "ODOM 0.12 0 0 1.0 0.0 24.0\n",
      "",
      "ODOM 0.2 0 0 1.0 0.0 24.0\n",
      "ODOM 0.22 0 0 1.0 0.0 24.0\n",
      "ODOM 0.24 0 0 1.0 0.0 24.0\n",
  });
  auto adapter = std::make_unique<ChassisSystemAdapter>(
      std::move(backend), config, [&now]() { return now; });
  ASSERT_TRUE(adapter->Open(nullptr));
  hardware.SetAdapterForTesting(std::move(adapter));

  auto states = hardware.export_state_interfaces();
  ASSERT_EQ(states.size(), 4U);
  const auto left_pos = [&states]() { return states[0].get_optional().value(); };
  const auto left_vel = [&states]() { return states[1].get_optional().value(); };

  const rclcpp::Time t(0, 0, RCL_STEADY_TIME);
  const rclcpp::Duration dt = rclcpp::Duration::from_seconds(0.02);

  // First frame: no integration yet.
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  EXPECT_DOUBLE_EQ(left_pos(), 0.0);

  // Second frame: integrates normally.
  now += std::chrono::milliseconds(20);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  const double pos_after_move = left_pos();
  EXPECT_GT(pos_after_move, 0.0);
  EXPECT_GT(left_vel(), 0.0);

  // Transient timeout (> 500 ms) with STATE only: freezes position and zeroes velocity, returns OK.
  now += std::chrono::milliseconds(600);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  EXPECT_DOUBLE_EQ(left_pos(), pos_after_move);
  EXPECT_DOUBLE_EQ(left_vel(), 0.0);

  // Transient recovery within 2000 ms: first frame resets baseline, next frame integrates.
  now += std::chrono::milliseconds(200);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  EXPECT_DOUBLE_EQ(left_pos(), pos_after_move);

  now += std::chrono::milliseconds(20);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  const double pos_after_recovery = left_pos();
  EXPECT_GT(pos_after_recovery, pos_after_move);

  // Persistent loss (> 2000 ms): returns ERROR and freezes wheel position.
  now += std::chrono::milliseconds(2100);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::ERROR);
  EXPECT_DOUBLE_EQ(left_pos(), pos_after_recovery);
  EXPECT_DOUBLE_EQ(left_vel(), 0.0);

  // Even when ODOM arrives again, latched fault keeps returning ERROR.
  now += std::chrono::milliseconds(20);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::ERROR);
  EXPECT_DOUBLE_EQ(left_pos(), pos_after_recovery);

  // Reactivation clears fault and resumes integration after baseline frame.
  EXPECT_EQ(
      hardware.on_deactivate(rclcpp_lifecycle::State()),
      hardware_interface::CallbackReturn::SUCCESS);
  EXPECT_EQ(
      hardware.on_activate(rclcpp_lifecycle::State()),
      hardware_interface::CallbackReturn::SUCCESS);
  now += std::chrono::milliseconds(20);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  EXPECT_DOUBLE_EQ(left_pos(), pos_after_recovery);
  now += std::chrono::milliseconds(20);
  EXPECT_EQ(hardware.read(t, dt), hardware_interface::return_type::OK);
  EXPECT_GT(left_pos(), pos_after_recovery);
}

}  // namespace
}  // namespace robot_hardware
