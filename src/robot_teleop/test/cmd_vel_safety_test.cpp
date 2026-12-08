#include "robot_teleop/cmd_vel_safety.hpp"

#include <gtest/gtest.h>

namespace {

TEST(CmdVelSafetyTest, ScalesAngularVelocityWhenLinearSpeedIsScaled) {
  geometry_msgs::msg::Twist twist;
  twist.linear.x = 1.0;
  twist.angular.z = 0.8;

  const auto limited = robot_teleop::ApplyDynamicSpeedLimit(twist, 0.25, 1.0);

  EXPECT_NEAR(limited.linear.x, 0.25, 1e-9);
  EXPECT_NEAR(limited.angular.z, 0.2, 1e-9);
}

TEST(CmdVelSafetyTest, ClampsPureRotationInDynamicSpeedLimitedZone) {
  geometry_msgs::msg::Twist twist;
  twist.angular.z = 1.4;

  const auto limited = robot_teleop::ApplyDynamicSpeedLimit(twist, 0.25, 0.5);

  EXPECT_NEAR(limited.linear.x, 0.0, 1e-9);
  EXPECT_NEAR(limited.angular.z, 0.5, 1e-9);
}

TEST(CmdVelSafetyTest, LeavesTwistUnchangedWhenLimitIsDisabled) {
  geometry_msgs::msg::Twist twist;
  twist.linear.x = 1.0;
  twist.angular.z = 1.4;

  const auto limited = robot_teleop::ApplyDynamicSpeedLimit(twist, 0.0, 0.5);

  EXPECT_NEAR(limited.linear.x, 1.0, 1e-9);
  EXPECT_NEAR(limited.angular.z, 1.4, 1e-9);
}

TEST(CmdVelSafetyTest, EvaluateCmdVelSafetyGate_EmergencyStop_PublishesZero) {
  robot_teleop::CmdVelSafetyGateRequest request;
  request.input_twist.linear.x = 0.4;
  request.input_twist.angular.z = 0.2;
  request.emergency_stop = true;

  const auto decision = robot_teleop::EvaluateCmdVelSafetyGate(request);

  EXPECT_TRUE(decision.stopped());
  EXPECT_EQ(decision.stop_reason, robot_teleop::CmdVelStopReason::kEmergencyStop);
  EXPECT_NEAR(decision.output_twist.linear.x, 0.0, 1e-9);
  EXPECT_NEAR(decision.output_twist.angular.z, 0.0, 1e-9);
}

TEST(CmdVelSafetyTest, EvaluateCmdVelSafetyGate_RuntimeSafetyStop_PublishesZero) {
  robot_teleop::CmdVelSafetyGateRequest request;
  request.input_twist.linear.x = 0.4;
  request.runtime_safety_stop = true;

  const auto decision = robot_teleop::EvaluateCmdVelSafetyGate(request);

  EXPECT_TRUE(decision.stopped());
  EXPECT_EQ(decision.stop_reason, robot_teleop::CmdVelStopReason::kRuntimeSafetyStop);
  EXPECT_NEAR(decision.output_twist.linear.x, 0.0, 1e-9);
}

TEST(CmdVelSafetyTest, EvaluateCmdVelSafetyGate_UnavailableInput_PublishesZero) {
  robot_teleop::CmdVelSafetyGateRequest request;
  request.input_twist.linear.x = 0.4;
  request.input_available = false;

  const auto decision = robot_teleop::EvaluateCmdVelSafetyGate(request);

  EXPECT_TRUE(decision.stopped());
  EXPECT_EQ(decision.stop_reason, robot_teleop::CmdVelStopReason::kInputUnavailable);
  EXPECT_NEAR(decision.output_twist.linear.x, 0.0, 1e-9);
}

TEST(CmdVelSafetyTest, EvaluateCmdVelSafetyGate_StaleInput_PublishesZero) {
  robot_teleop::CmdVelSafetyGateRequest request;
  request.input_twist.linear.x = 0.4;
  request.input_fresh = false;

  const auto decision = robot_teleop::EvaluateCmdVelSafetyGate(request);

  EXPECT_TRUE(decision.stopped());
  EXPECT_EQ(decision.stop_reason, robot_teleop::CmdVelStopReason::kInputStale);
  EXPECT_NEAR(decision.output_twist.linear.x, 0.0, 1e-9);
}

TEST(CmdVelSafetyTest, EvaluateCmdVelSafetyGate_FreshInput_AppliesDynamicLimit) {
  robot_teleop::CmdVelSafetyGateRequest request;
  request.input_twist.linear.x = 1.0;
  request.input_twist.angular.z = 0.8;
  request.dynamic_speed_limit_mps = 0.5;
  request.dynamic_angular_limit_radps = 0.6;

  const auto decision = robot_teleop::EvaluateCmdVelSafetyGate(request);

  EXPECT_FALSE(decision.stopped());
  EXPECT_EQ(decision.stop_reason, robot_teleop::CmdVelStopReason::kNone);
  EXPECT_NEAR(decision.output_twist.linear.x, 0.5, 1e-9);
  EXPECT_NEAR(decision.output_twist.angular.z, 0.4, 1e-9);
}

TEST(CmdVelSafetyTest, SelectCommandSource_ManualTakeover_ChoosesTeleop) {
  EXPECT_EQ(robot_teleop::SelectCommandSource(true, "nav2"), "teleop");
  EXPECT_EQ(robot_teleop::SelectCommandSource(false, "nav2"), "nav2");
}

TEST(CmdVelSafetyTest, DescribeCommandState_ReportsHighestPriorityState) {
  EXPECT_EQ(robot_teleop::DescribeCommandState(true, true, true, "nav2"), "emergency_stop");
  EXPECT_EQ(robot_teleop::DescribeCommandState(false, true, true, "nav2"), "safety_stop");
  EXPECT_EQ(robot_teleop::DescribeCommandState(false, false, true, "nav2"),
            "manual_takeover:teleop");
  EXPECT_EQ(robot_teleop::DescribeCommandState(false, false, false, "nav2"), "nav2");
}

TEST(CmdVelSafetyTest, EvaluateStampedMotionCommand_DropsStaleEpochAndInvalidTimestamps) {
  constexpr std::int64_t kMs = 1000000LL;
  robot_teleop::StampedMotionCommandInput cmd;
  cmd.motion_epoch = 5U;
  cmd.stamp_ns = 1000 * kMs;
  cmd.clock_domain = static_cast<std::uint8_t>(robot_teleop::MotionClockDomain::kMonotonic);
  cmd.source_id = "pure_pursuit";
  cmd.twist.linear.x = 0.4;

  robot_teleop::StampedMotionEvalConfig cfg;
  cfg.active_motion_epoch = 6U;
  cfg.expected_clock_domain = static_cast<std::uint8_t>(robot_teleop::MotionClockDomain::kMonotonic);
  cfg.now_ns = 1050 * kMs;

  // 1) Old motion_epoch late frame -> dropped with zero twist.
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_FALSE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kEpochMismatch);
    EXPECT_DOUBLE_EQ(res.output_twist.linear.x, 0.0);
  }

  // 2) Matching epoch + fresh monotonic stamp -> accepted.
  cmd.motion_epoch = 6U;
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_TRUE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kAccepted);
    EXPECT_DOUBLE_EQ(res.output_twist.linear.x, 0.4);
  }

  // 3) Stale timestamp (> 500ms) -> rejected.
  cfg.now_ns = 1600 * kMs;
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_FALSE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kStale);
  }

  // 4) Future skew (> 100ms ahead) -> rejected.
  cfg.now_ns = 800 * kMs;
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_FALSE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kFutureSkew);
  }

  // 5) Clock jump backward -> rejected.
  cfg.now_ns = 1050 * kMs;
  cfg.has_last_accepted_stamp = true;
  cfg.last_accepted_stamp_ns = 1010 * kMs;
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_FALSE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kClockJumpBack);
  }

  // 6) Cancel pending -> rejected with zero twist.
  cfg.has_last_accepted_stamp = false;
  cfg.cancel_pending = true;
  {
    const auto res = robot_teleop::EvaluateStampedMotionCommand(cmd, cfg);
    EXPECT_FALSE(res.accepted);
    EXPECT_EQ(res.reason, robot_teleop::StampedMotionRejectReason::kCancelPending);
  }
}

TEST(CmdVelSafetyTest, UpdateLatchedHealthSpeedCap_LatchTtlGenerationAndFiveWindowRecovery) {
  constexpr std::int64_t kSec = 1000000000LL;
  robot_teleop::LatchedHealthSpeedCapState state;

  // 1) Degraded packet latches cap 0.15 m/s + stop_new_dispatch.
  robot_teleop::HealthSpeedCapInput deg;
  deg.monitor_generation = 1U;
  deg.monitor_instance_id = "inst-a";
  deg.msg_seq = 10U;
  deg.valid_until_mono_ns = 20 * kSec;
  deg.max_linear_mps = 0.15;
  deg.max_angular_radps = 0.30;
  deg.stop_new_dispatch = true;
  deg.healthy = false;
  deg.runq_sample_mono_ns = 10 * kSec;
  deg.net_sample_mono_ns = 10 * kSec;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &deg, 11 * kSec, 5U));
  EXPECT_TRUE(state.latched);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
  EXPECT_TRUE(state.stop_new_dispatch);

  // 2) Out-of-order older msg_seq in same generation is ignored.
  robot_teleop::HealthSpeedCapInput old_seq = deg;
  old_seq.msg_seq = 9U;
  old_seq.healthy = true;
  old_seq.stop_new_dispatch = false;
  EXPECT_FALSE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &old_seq, 12 * kSec, 5U));
  EXPECT_EQ(state.last_msg_seq, 10U);

  // 3) TTL expiry marks expired but NEVER relaxes latch.
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, nullptr, 25 * kSec, 5U));
  EXPECT_TRUE(state.expired);
  EXPECT_TRUE(state.latched);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
  EXPECT_TRUE(state.stop_new_dispatch);

  // 4) New generation (gen=2) first healthy packet does NOT relax latch.
  robot_teleop::HealthSpeedCapInput rec;
  rec.monitor_generation = 2U;
  rec.monitor_instance_id = "inst-b";
  rec.msg_seq = 1U;
  rec.valid_until_mono_ns = 100 * kSec;
  rec.max_linear_mps = 0.8;
  rec.max_angular_radps = 1.2;
  rec.stop_new_dispatch = false;
  rec.telemetry_stale = false;
  rec.healthy = true;
  rec.runq_sample_mono_ns = 30 * kSec;
  rec.net_sample_mono_ns = 30 * kSec;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, 31 * kSec, 5U));
  EXPECT_TRUE(state.latched);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
  EXPECT_EQ(state.consecutive_recover_windows, 1U);

  // 5) Late packet from old generation (gen=1) is dropped.
  robot_teleop::HealthSpeedCapInput old_gen = deg;
  old_gen.msg_seq = 99U;
  EXPECT_FALSE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &old_gen, 32 * kSec, 5U));
  EXPECT_EQ(state.active_generation, 2U);

  // 6) Repeated sample_mono_ns does NOT advance recovery window count.
  rec.msg_seq = 2U;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, 33 * kSec, 5U));
  EXPECT_TRUE(state.latched);
  EXPECT_EQ(state.consecutive_recover_windows, 1U);

  // 7) Four more distinct fresh healthy windows (total 5) unlatch cap & dispatch.
  for (int w = 2; w <= 5; ++w) {
    rec.msg_seq = static_cast<std::uint64_t>(w + 1);
    rec.runq_sample_mono_ns = (30 + w) * kSec;
    rec.net_sample_mono_ns = (30 + w) * kSec;
    ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, (31 + w) * kSec, 5U));
    if (w < 5) {
      EXPECT_TRUE(state.latched);
      EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
    }
  }
  EXPECT_FALSE(state.latched);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.0);
  EXPECT_FALSE(state.stop_new_dispatch);
}

TEST(CmdVelSafetyTest, HealthyMessageTtlExpiryFailsClosedAndRequiresFiveFreshRecoveryWindows) {
  constexpr std::int64_t kSec = 1000000000LL;
  robot_teleop::LatchedHealthSpeedCapState state;

  // Before first message: bypass (no latch, no dispatch block).
  EXPECT_FALSE(robot_teleop::UpdateLatchedHealthSpeedCap(state, nullptr, 5 * kSec, 5U));
  EXPECT_FALSE(state.latched);
  EXPECT_FALSE(state.stop_new_dispatch);

  // Receive a healthy message first.
  robot_teleop::HealthSpeedCapInput ok_msg;
  ok_msg.monitor_generation = 1U;
  ok_msg.monitor_instance_id = "inst-ok";
  ok_msg.msg_seq = 1U;
  ok_msg.valid_until_mono_ns = 15 * kSec;
  ok_msg.max_linear_mps = 0.8;
  ok_msg.max_angular_radps = 1.2;
  ok_msg.stop_new_dispatch = false;
  ok_msg.telemetry_stale = false;
  ok_msg.healthy = true;
  ok_msg.runq_sample_mono_ns = 10 * kSec;
  ok_msg.net_sample_mono_ns = 10 * kSec;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &ok_msg, 11 * kSec, 5U));
  EXPECT_FALSE(state.latched);
  EXPECT_FALSE(state.stop_new_dispatch);
  EXPECT_FALSE(state.expired);

  // Monitor exits and TTL expires -> must fail closed into conservative latch + stop_new_dispatch.
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, nullptr, 20 * kSec, 5U));
  EXPECT_TRUE(state.expired);
  EXPECT_TRUE(state.latched);
  EXPECT_TRUE(state.stop_new_dispatch);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
  EXPECT_DOUBLE_EQ(state.latched_angular_radps, 0.30);

  // Recovery requires 5 consecutive fresh healthy windows.
  robot_teleop::HealthSpeedCapInput rec = ok_msg;
  rec.monitor_generation = 2U;
  rec.valid_until_mono_ns = 100 * kSec;
  for (int w = 1; w <= 5; ++w) {
    rec.msg_seq = static_cast<std::uint64_t>(w);
    rec.runq_sample_mono_ns = (30 + w) * kSec;
    rec.net_sample_mono_ns = (30 + w) * kSec;
    ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, (31 + w) * kSec, 5U));
    if (w < 5) {
      EXPECT_TRUE(state.latched);
      EXPECT_TRUE(state.stop_new_dispatch);
    } else {
      EXPECT_FALSE(state.latched);
      EXPECT_FALSE(state.stop_new_dispatch);
    }
  }
}

TEST(CmdVelSafetyTest, FreshPacketAfterUnnoticedTtlGapStillLatchesAndRequiresFiveRecoveryWindows) {
  constexpr std::int64_t kSec = 1000000000LL;
  robot_teleop::LatchedHealthSpeedCapState state;

  // Last healthy packet has TTL = 20s.
  robot_teleop::HealthSpeedCapInput ok_msg;
  ok_msg.monitor_generation = 1U;
  ok_msg.monitor_instance_id = "inst-gap";
  ok_msg.msg_seq = 1U;
  ok_msg.valid_until_mono_ns = 20 * kSec;
  ok_msg.max_linear_mps = 0.8;
  ok_msg.max_angular_radps = 1.2;
  ok_msg.stop_new_dispatch = false;
  ok_msg.telemetry_stale = false;
  ok_msg.healthy = true;
  ok_msg.runq_sample_mono_ns = 10 * kSec;
  ok_msg.net_sample_mono_ns = 10 * kSec;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &ok_msg, 11 * kSec, 5U));
  EXPECT_FALSE(state.latched);
  EXPECT_FALSE(state.stop_new_dispatch);

  // No intermediate nullptr Tick: a fresh healthy packet arrives at t = 22s (> 20s TTL).
  // Prior expiry must be settled first so the fresh packet cannot bypass the latch.
  robot_teleop::HealthSpeedCapInput rec = ok_msg;
  rec.msg_seq = 2U;
  rec.valid_until_mono_ns = 100 * kSec;
  rec.runq_sample_mono_ns = 21 * kSec;
  rec.net_sample_mono_ns = 21 * kSec;
  ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, 22 * kSec, 5U));
  EXPECT_TRUE(state.latched);
  EXPECT_TRUE(state.stop_new_dispatch);
  EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.15);
  EXPECT_DOUBLE_EQ(state.latched_angular_radps, 0.30);
  EXPECT_EQ(state.consecutive_recover_windows, 1U);

  // Four more consecutive fresh healthy recovery windows (total 5) are required to clear.
  for (int w = 2; w <= 5; ++w) {
    rec.msg_seq = static_cast<std::uint64_t>(w + 1);
    rec.runq_sample_mono_ns = (20 + w) * kSec;
    rec.net_sample_mono_ns = (20 + w) * kSec;
    ASSERT_TRUE(robot_teleop::UpdateLatchedHealthSpeedCap(state, &rec, (21 + w) * kSec, 5U));
    if (w < 5) {
      EXPECT_TRUE(state.latched);
      EXPECT_TRUE(state.stop_new_dispatch);
    } else {
      EXPECT_FALSE(state.latched);
      EXPECT_FALSE(state.stop_new_dispatch);
      EXPECT_DOUBLE_EQ(state.latched_linear_mps, 0.0);
      EXPECT_DOUBLE_EQ(state.latched_angular_radps, 0.0);
    }
  }
}

}  // namespace
