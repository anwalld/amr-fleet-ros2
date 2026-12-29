#include "robot_hardware/chassis_system_adapter.hpp"

#include <deque>
#include <limits>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include <gtest/gtest.h>

#include "robot_hardware/mock_backend.hpp"

namespace robot_hardware {
namespace {

class ScriptedBackend final : public ChassisBackend {
 public:
  explicit ScriptedBackend(std::deque<std::string> reads) : reads_(std::move(reads)) {}

  std::string Name() const override { return "scripted"; }

  bool Open(std::string*) override {
    open_ = true;
    return true;
  }

  void Close() override { open_ = false; }

  bool IsOpen() const override { return open_; }

  bool WriteCommand(const ChassisCommand& command, std::string*) override {
    last_command_ = command;
    return open_;
  }

  std::optional<std::string> Read(std::string*) override {
    if (reads_.empty()) {
      return std::nullopt;
    }
    std::string next = reads_.front();
    reads_.pop_front();
    return next;
  }

  ChassisCommand LastCommand() const { return last_command_; }

 private:
  bool open_ = false;
  std::deque<std::string> reads_;
  ChassisCommand last_command_;
};

}  // namespace

TEST(ChassisSystemAdapterTest, Constructor_NullBackend_ThrowsInvalidArgument) {
  EXPECT_THROW(ChassisSystemAdapter(nullptr), std::invalid_argument);
}

TEST(ChassisSystemAdapterTest, ValidateCalibration_DefaultReferenceConfiguration_Succeeds) {
  ChassisSystemAdapterConfig config;
  std::string error;

  EXPECT_TRUE(ValidateChassisSystemAdapterConfig(config, &error));
  EXPECT_TRUE(error.empty());
  EXPECT_DOUBLE_EQ(config.track_width_m, 0.43);
}

TEST(ChassisSystemAdapterTest, Constructor_InvalidCalibration_ThrowsBeforeBackendUse) {
  ChassisSystemAdapterConfig config;
  config.track_width_m = 0.0;

  EXPECT_THROW(
      ChassisSystemAdapter(std::make_unique<MockBackend>(), config), std::invalid_argument);
}

TEST(ChassisSystemAdapterTest, ValidateCalibration_NonFiniteGeometry_Fails) {
  ChassisSystemAdapterConfig config;
  config.wheel_diameter_m = std::numeric_limits<double>::quiet_NaN();
  std::string error;

  EXPECT_FALSE(ValidateChassisSystemAdapterConfig(config, &error));
  EXPECT_NE(error.find("wheel_diameter_m"), std::string::npos);
}

TEST(ChassisSystemAdapterTest, ValidateCalibration_NonIdentityEncoderCorrection_FailsClearly) {
  ChassisSystemAdapterConfig config;
  config.left_direction_sign = -1;
  std::string error;

  EXPECT_FALSE(ValidateChassisSystemAdapterConfig(config, &error));
  EXPECT_NE(error.find("raw wheel encoders"), std::string::npos);
}

TEST(ChassisSystemAdapterTest, Write_ClosedBackend_ReturnsError) {
  ChassisSystemAdapter adapter(std::make_unique<MockBackend>());

  std::string error;
  const bool ok = adapter.Write(ChassisCommand{}, &error);

  EXPECT_FALSE(ok);
  EXPECT_EQ(error, "chassis backend is not open");
}

TEST(ChassisSystemAdapterTest, Read_MockDiffDriveCommand_IntegratesPlanarState) {
  auto backend = std::make_unique<MockBackend>();
  const MockBackend* backend_ptr = backend.get();
  ChassisSystemAdapter adapter(std::move(backend));
  ASSERT_TRUE(adapter.Open(nullptr));
  ChassisCommand command;
  command.linear_x_mps = 0.5;
  command.linear_y_mps = 0.25;
  command.angular_z_radps = 0.2;
  ASSERT_TRUE(adapter.Write(command, nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(2.0, &state, nullptr));

  EXPECT_TRUE(state.backend_open);
  EXPECT_TRUE(state.connected);
  EXPECT_EQ(state.backend_name, "mock");
  EXPECT_NEAR(state.x_m, 1.0, 1e-9);
  EXPECT_NEAR(state.y_m, 0.0, 1e-9);
  EXPECT_NEAR(state.yaw_rad, 0.4, 1e-9);
  EXPECT_NEAR(state.linear_x_mps, 0.5, 1e-9);
  EXPECT_NEAR(state.linear_y_mps, 0.0, 1e-9);
  EXPECT_NEAR(state.angular_z_radps, 0.2, 1e-9);
  EXPECT_NEAR(backend_ptr->LastCommand().linear_y_mps, 0.0, 1e-9);
  EXPECT_NE(state.wheel_speeds.rpm[0], state.wheel_speeds.rpm[1]);
}

TEST(ChassisSystemAdapterTest, Read_MockDiffDrive_UsesConfiguredEffectiveTrackWidth) {
  ChassisSystemAdapterConfig config;
  config.track_width_m = 0.50;
  ChassisSystemAdapter adapter(std::make_unique<MockBackend>(), config);
  ASSERT_TRUE(adapter.Open(nullptr));
  ChassisCommand command;
  command.angular_z_radps = 1.0;
  ASSERT_TRUE(adapter.Write(command, nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(0.1, &state, nullptr));
  const WheelSpeeds expected = EstimateWheelSpeeds(
      command, "diff_drive", config.wheel_diameter_m, config.wheel_base_m,
      config.track_width_m);

  EXPECT_NEAR(state.wheel_speeds.rpm[0], expected.rpm[0], 1e-9);
  EXPECT_NEAR(state.wheel_speeds.rpm[1], expected.rpm[1], 1e-9);
}

TEST(ChassisSystemAdapterTest, Read_MockMecanumCommand_PreservesSidewaysVelocity) {
  auto backend = std::make_unique<MockBackend>();
  const MockBackend* backend_ptr = backend.get();
  ChassisSystemAdapterConfig config;
  config.kinematics_model = "mecanum";
  ChassisSystemAdapter adapter(std::move(backend), config);
  ASSERT_TRUE(adapter.Open(nullptr));
  ChassisCommand command;
  command.linear_x_mps = 0.5;
  command.linear_y_mps = 0.25;
  ASSERT_TRUE(adapter.Write(command, nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(1.0, &state, nullptr));

  EXPECT_NEAR(state.x_m, 0.5, 1e-9);
  EXPECT_NEAR(state.y_m, 0.25, 1e-9);
  EXPECT_NEAR(state.linear_y_mps, 0.25, 1e-9);
  EXPECT_NEAR(backend_ptr->LastCommand().linear_y_mps, 0.25, 1e-9);
}

TEST(ChassisSystemAdapterTest, Read_MockFourWheelSteerAliasDegradesToDiffDrive) {
  auto backend = std::make_unique<MockBackend>();
  const MockBackend* backend_ptr = backend.get();
  ChassisSystemAdapterConfig config;
  config.kinematics_model = "four_ws4wd";
  ChassisSystemAdapter adapter(std::move(backend), config);
  ASSERT_TRUE(adapter.Open(nullptr));
  ChassisCommand command;
  command.linear_x_mps = 0.5;
  command.linear_y_mps = 0.25;
  ASSERT_TRUE(adapter.Write(command, nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(1.0, &state, nullptr));

  EXPECT_NEAR(state.x_m, 0.5, 1e-9);
  EXPECT_NEAR(state.y_m, 0.0, 1e-9);
  EXPECT_NEAR(state.linear_y_mps, 0.0, 1e-9);
  EXPECT_NEAR(backend_ptr->LastCommand().linear_y_mps, 0.0, 1e-9);
}

TEST(ChassisSystemAdapterTest, Read_TextPackets_UpdatesMeasuredState) {
  auto backend = std::make_unique<ScriptedBackend>(
      std::deque<std::string>{"ODOM 1.25 0.10 0.02 0.30 -0.04 24.1\nSTATE simulated 23.8\n"});
  ChassisSystemAdapter adapter(std::move(backend));
  ASSERT_TRUE(adapter.Open(nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(0.02, &state, nullptr));

  EXPECT_TRUE(state.connected);
  EXPECT_NEAR(state.x_m, 1.25, 1e-9);
  EXPECT_NEAR(state.y_m, 0.10, 1e-9);
  EXPECT_NEAR(state.yaw_rad, 0.02, 1e-9);
  EXPECT_NEAR(state.linear_x_mps, 0.30, 1e-9);
  EXPECT_NEAR(state.angular_z_radps, -0.04, 1e-9);
  EXPECT_EQ(state.hardware_status, "simulated");
  EXPECT_NEAR(state.battery_voltage, 23.8, 1e-9);
  EXPECT_EQ(state.packet_sequence, 2U);
}

TEST(ChassisSystemAdapterTest, SetKinematicsModel_DiffDriveToMecanum_PreservesSidewaysVelocity) {
  auto backend = std::make_unique<MockBackend>();
  const MockBackend* backend_ptr = backend.get();
  ChassisSystemAdapter adapter(std::move(backend));
  ASSERT_TRUE(adapter.Open(nullptr));
  adapter.SetKinematicsModel("mecanum");
  ChassisCommand command;
  command.linear_y_mps = 0.25;
  ASSERT_TRUE(adapter.Write(command, nullptr));

  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(1.0, &state, nullptr));

  EXPECT_NEAR(state.y_m, 0.25, 1e-9);
  EXPECT_NEAR(backend_ptr->LastCommand().linear_y_mps, 0.25, 1e-9);
}

TEST(ChassisSystemAdapterTest, ResetOdometry_IntegratedMockState_ClearsPoseOnly) {
  ChassisSystemAdapter adapter(std::make_unique<MockBackend>());
  ASSERT_TRUE(adapter.Open(nullptr));
  ChassisCommand command;
  command.linear_x_mps = 0.5;
  ASSERT_TRUE(adapter.Write(command, nullptr));
  ChassisSystemState state;
  ASSERT_TRUE(adapter.Read(1.0, &state, nullptr));
  ASSERT_NEAR(state.x_m, 0.5, 1e-9);

  adapter.ResetOdometry();
  state = adapter.State();

  EXPECT_NEAR(state.x_m, 0.0, 1e-9);
  EXPECT_NEAR(state.y_m, 0.0, 1e-9);
  EXPECT_NEAR(state.yaw_rad, 0.0, 1e-9);
  EXPECT_NEAR(state.linear_x_mps, 0.5, 1e-9);
}

TEST(ChassisSystemAdapterTest, Read_MalformedTextPacket_ReturnsObservableError) {
  auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{"NOPE bad packet\n"});
  ChassisSystemAdapter adapter(std::move(backend));
  ASSERT_TRUE(adapter.Open(nullptr));

  std::string error;
  ChassisSystemState state;
  const bool ok = adapter.Read(0.02, &state, &error);

  EXPECT_FALSE(ok);
  EXPECT_EQ(error, "ignored malformed chassis packet line");
  EXPECT_FALSE(state.connected);
}

TEST(ChassisSystemAdapterTest, Close_OpenBackend_DropsConnectionState) {
  ChassisSystemAdapter adapter(std::make_unique<MockBackend>());
  ASSERT_TRUE(adapter.Open(nullptr));

  adapter.Close();

  EXPECT_FALSE(adapter.State().backend_open);
  EXPECT_FALSE(adapter.State().connected);
}

TEST(ChassisSystemAdapterTest, Read_OdometryTimeoutAndStateOnly_FreezesWheelSpeeds) {
  auto now = std::chrono::steady_clock::time_point(std::chrono::milliseconds(1000));
  auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{
      "ODOM 0.0 0.0 0.0 1.0 0.0 24.0\n",
      "ODOM 0.1 0.0 0.0 1.0 0.0 24.0\n",
      "STATE running 24.0\n",
      "STATE running 24.0\n",
      "ODOM 0.5 0.0 0.0 1.0 0.0 24.0\n",
      "ODOM 0.6 0.0 0.0 1.0 0.0 24.0\n",
  });
  ChassisSystemAdapterConfig config;
  config.odom_timeout_ms = 500;
  config.odom_fault_timeout_ms = 2000;
  ChassisSystemAdapter adapter(std::move(backend), config, [&now]() { return now; });
  ASSERT_TRUE(adapter.Open(nullptr));

  ChassisSystemState state;
  std::string error;

  // First valid odom establishes time baseline without integrating prior gap.
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_FALSE(state.odom_integrable);
  EXPECT_EQ(state.odom_packet_sequence, 1U);

  // Second valid odom within 500 ms is integrable.
  now += std::chrono::milliseconds(100);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_TRUE(state.odom_integrable);
  EXPECT_GT(state.wheel_speeds.rpm[0], 0.0);

  // Exactly at 500 ms boundary is still valid.
  now += std::chrono::milliseconds(500);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_FALSE(state.odom_timed_out);
  EXPECT_GT(state.wheel_speeds.rpm[0], 0.0);

  // Exceeding 500 ms with STATE-only packets must NOT renew odometry freshness.
  now += std::chrono::milliseconds(100);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.connected);
  EXPECT_FALSE(state.odom_valid);
  EXPECT_TRUE(state.odom_timed_out);
  EXPECT_FALSE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_integrable);
  EXPECT_DOUBLE_EQ(state.linear_x_mps, 0.0);
  EXPECT_DOUBLE_EQ(state.wheel_speeds.rpm[0], 0.0);
  EXPECT_EQ(state.odom_packet_sequence, 2U);

  // Transient outage (< 2000 ms) recovers automatically on next valid ODOM without backfilling gap.
  now += std::chrono::milliseconds(400);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_FALSE(state.odom_timed_out);
  EXPECT_FALSE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_integrable);  // Recovery frame resets baseline.

  now += std::chrono::milliseconds(20);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_TRUE(state.odom_integrable);
  EXPECT_GT(state.wheel_speeds.rpm[0], 0.0);
}

TEST(ChassisSystemAdapterTest, Read_GapBeforeFreshBatch_DoesNotBackfillOrBypassLatch) {
  const std::string odom = "ODOM 1 0 0 1 0\n";
  for (const int gap_ms : {500, 501, 2000, 2001}) {
    SCOPED_TRACE(gap_ms);
    auto now = std::chrono::steady_clock::time_point{};
    auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{
        "ODOM 0 0 0 1 0\n", odom + odom, odom, odom});
    ChassisSystemAdapter adapter(std::move(backend), {}, [&now]() { return now; });
    ASSERT_TRUE(adapter.Open(nullptr));
    ChassisSystemState state;
    ASSERT_TRUE(adapter.Read(0.02, &state, nullptr));

    // No intervening read to set odom_timed_out before the new batch arrives.
    now += std::chrono::milliseconds(gap_ms);
    const bool ok = adapter.Read(gap_ms / 1000.0, &state, nullptr);
    EXPECT_EQ(state.odom_integrable, gap_ms <= 500);
    EXPECT_EQ(state.odom_fault_latched, gap_ms > 2000);
    if (gap_ms > 2000) {
      EXPECT_FALSE(ok);
      EXPECT_FALSE(state.odom_valid);
      EXPECT_EQ(state.odom_packet_sequence, 1U);
      EXPECT_DOUBLE_EQ(state.x_m, 0.0);
      EXPECT_DOUBLE_EQ(state.wheel_speeds.rpm[0], 0.0);
      now += std::chrono::milliseconds(20);
      EXPECT_FALSE(adapter.Read(0.02, &state, nullptr));
      adapter.Reactivate();
    } else {
      EXPECT_TRUE(ok);
      EXPECT_TRUE(state.odom_valid);
      EXPECT_EQ(state.odom_packet_sequence, 3U);
      EXPECT_DOUBLE_EQ(state.x_m, 1.0);
    }
    now += std::chrono::milliseconds(20);
    ASSERT_TRUE(adapter.Read(0.02, &state, nullptr));
    EXPECT_TRUE(state.odom_valid);
    EXPECT_EQ(state.odom_integrable, gap_ms <= 2000);
  }
}

TEST(ChassisSystemAdapterTest, Read_LateFirstPacket_RespectsStartupLatchPolicy) {
  for (const bool latch : {false, true}) {
    SCOPED_TRACE(latch);
    auto now = std::chrono::steady_clock::time_point{};
    auto backend = std::make_unique<ScriptedBackend>(
        std::deque<std::string>{"ODOM 0 0 0 1 0\n"});
    ChassisSystemAdapterConfig config;
    config.latch_fault_before_first_odom = latch;
    ChassisSystemAdapter adapter(std::move(backend), config, [&now]() { return now; });
    ASSERT_TRUE(adapter.Open(nullptr));
    ChassisSystemState state;
    now += std::chrono::milliseconds(2001);
    EXPECT_EQ(adapter.Read(2.001, &state, nullptr), !latch);
    EXPECT_EQ(state.odom_fault_latched, latch);
    EXPECT_EQ(state.odom_valid, !latch);
    EXPECT_FALSE(state.odom_integrable);
  }
}

TEST(ChassisSystemAdapterTest, Read_PersistentOdometryLoss_LatchesFaultUntilReactivated) {
  auto now = std::chrono::steady_clock::time_point(std::chrono::milliseconds(1000));
  auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{
      "ODOM 0.0 0.0 0.0 1.0 0.0 24.0\n",
      "",
      "ODOM 1.0 0.0 0.0 1.0 0.0 24.0\n",
      "ODOM 1.1 0.0 0.0 1.0 0.0 24.0\n",
      "ODOM 1.2 0.0 0.0 1.0 0.0 24.0\n",
  });
  ChassisSystemAdapterConfig config;
  config.odom_timeout_ms = 500;
  config.odom_fault_timeout_ms = 2000;
  ChassisSystemAdapter adapter(std::move(backend), config, [&now]() { return now; });
  ASSERT_TRUE(adapter.Open(nullptr));

  ChassisSystemState state;
  std::string error;
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));

  // Exceed persistent loss threshold (> 2000 ms).
  now += std::chrono::milliseconds(2001);
  EXPECT_FALSE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_valid);
  EXPECT_FALSE(state.odom_integrable);
  EXPECT_DOUBLE_EQ(state.wheel_speeds.rpm[0], 0.0);

  // Subsequent valid ODOM must NOT auto-recover while fault is latched.
  now += std::chrono::milliseconds(20);
  EXPECT_FALSE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_valid);
  EXPECT_DOUBLE_EQ(state.wheel_speeds.rpm[0], 0.0);

  // Explicit reactivation clears fault and allows recovery.
  adapter.Reactivate();
  now += std::chrono::milliseconds(20);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_FALSE(state.odom_fault_latched);
  EXPECT_TRUE(state.odom_valid);
  EXPECT_FALSE(state.odom_integrable);

  now += std::chrono::milliseconds(20);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_TRUE(state.odom_integrable);
  EXPECT_GT(state.wheel_speeds.rpm[0], 0.0);
}

TEST(ChassisSystemAdapterTest, Read_StartupWithoutFirstFrame_LatchesFaultAfterGrace) {
  auto now = std::chrono::steady_clock::time_point(std::chrono::milliseconds(1000));
  auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{"", ""});
  ChassisSystemAdapterConfig config;
  config.odom_timeout_ms = 500;
  config.odom_fault_timeout_ms = 2000;
  ChassisSystemAdapter adapter(std::move(backend), config, [&now]() { return now; });
  ASSERT_TRUE(adapter.Open(nullptr));

  ChassisSystemState state;
  std::string error;
  now += std::chrono::milliseconds(600);
  adapter.Read(0.02, &state, &error);
  EXPECT_FALSE(state.odom_valid);
  EXPECT_TRUE(state.odom_timed_out);
  EXPECT_FALSE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_integrable);

  now += std::chrono::milliseconds(1500);
  EXPECT_FALSE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_fault_latched);
  EXPECT_FALSE(state.odom_integrable);
}

TEST(ChassisSystemAdapterTest, Read_DriverModeWaitsForFirstFrameWithoutLatchingThenLatchesOnLoss) {
  auto now = std::chrono::steady_clock::time_point(std::chrono::milliseconds(1000));
  auto backend = std::make_unique<ScriptedBackend>(std::deque<std::string>{
      "",
      "ODOM 0.0 0.0 0.0 1.0 0.0 24.0\n",
      "ODOM 0.02 0.0 0.0 1.0 0.0 24.0\n",
      "",
  });
  ChassisSystemAdapterConfig config;
  config.odom_timeout_ms = 500;
  config.odom_fault_timeout_ms = 2000;
  config.latch_fault_before_first_odom = false;
  ChassisSystemAdapter adapter(std::move(backend), config, [&now]() { return now; });
  ASSERT_TRUE(adapter.Open(nullptr));

  ChassisSystemState state;
  std::string error;
  // Waiting > 2000 ms before first ODOM freezes output without latching fault.
  now += std::chrono::milliseconds(3000);
  adapter.Read(0.02, &state, &error);
  EXPECT_FALSE(state.odom_valid);
  EXPECT_FALSE(state.odom_integrable);
  EXPECT_FALSE(state.odom_fault_latched);

  // First ODOM establishes baseline and next ODOM integrates normally.
  now += std::chrono::milliseconds(20);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_FALSE(state.odom_integrable);
  now += std::chrono::milliseconds(20);
  ASSERT_TRUE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_valid);
  EXPECT_TRUE(state.odom_integrable);

  // Persistent loss AFTER receiving ODOM still latches fault.
  now += std::chrono::milliseconds(2001);
  EXPECT_FALSE(adapter.Read(0.02, &state, &error));
  EXPECT_TRUE(state.odom_fault_latched);
}

}  // namespace robot_hardware
