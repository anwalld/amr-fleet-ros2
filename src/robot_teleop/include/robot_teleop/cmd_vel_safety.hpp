#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>

#include "geometry_msgs/msg/twist.hpp"

namespace robot_teleop {

inline geometry_msgs::msg::Twist MakeZeroTwist() {
  geometry_msgs::msg::Twist twist;
  return twist;
}

inline geometry_msgs::msg::Twist ApplyDynamicSpeedLimit(
    geometry_msgs::msg::Twist twist, const double linear_limit_mps,
    const double angular_limit_radps) {
  if (linear_limit_mps <= 0.0) {
    return twist;
  }

  const double linear_speed = std::hypot(twist.linear.x, twist.linear.y);
  if (linear_speed > linear_limit_mps && linear_speed > 0.0) {
    const double scale = linear_limit_mps / linear_speed;
    twist.linear.x *= scale;
    twist.linear.y *= scale;
    twist.angular.z *= scale;
  }

  if (angular_limit_radps > 0.0) {
    twist.angular.z = std::clamp(twist.angular.z, -angular_limit_radps, angular_limit_radps);
  }
  return twist;
}

enum class CmdVelStopReason {
  kNone,
  kEmergencyStop,
  kRuntimeSafetyStop,
  kInputUnavailable,
  kInputStale,
};

struct CmdVelSafetyGateRequest {
  geometry_msgs::msg::Twist input_twist;
  bool emergency_stop = false;
  bool runtime_safety_stop = false;
  bool input_available = true;
  bool input_fresh = true;
  double dynamic_speed_limit_mps = 0.0;
  double dynamic_angular_limit_radps = 0.6;
};

struct CmdVelSafetyGateDecision {
  geometry_msgs::msg::Twist output_twist;
  CmdVelStopReason stop_reason = CmdVelStopReason::kNone;

  bool stopped() const { return stop_reason != CmdVelStopReason::kNone; }
};

inline std::string SelectCommandSource(const bool manual_takeover,
                                       const std::string& active_source) {
  return manual_takeover ? "teleop" : active_source;
}

inline std::string DescribeCommandState(const bool emergency_stop,
                                        const bool runtime_safety_stop,
                                        const bool manual_takeover,
                                        const std::string& active_source) {
  if (emergency_stop) {
    return "emergency_stop";
  }
  if (runtime_safety_stop) {
    return "safety_stop";
  }
  if (manual_takeover) {
    return "manual_takeover:teleop";
  }
  return active_source;
}

inline CmdVelSafetyGateDecision EvaluateCmdVelSafetyGate(
    const CmdVelSafetyGateRequest& request) {
  CmdVelSafetyGateDecision decision;
  if (request.emergency_stop) {
    decision.output_twist = MakeZeroTwist();
    decision.stop_reason = CmdVelStopReason::kEmergencyStop;
    return decision;
  }
  if (request.runtime_safety_stop) {
    decision.output_twist = MakeZeroTwist();
    decision.stop_reason = CmdVelStopReason::kRuntimeSafetyStop;
    return decision;
  }
  if (!request.input_available) {
    decision.output_twist = MakeZeroTwist();
    decision.stop_reason = CmdVelStopReason::kInputUnavailable;
    return decision;
  }
  if (!request.input_fresh) {
    decision.output_twist = MakeZeroTwist();
    decision.stop_reason = CmdVelStopReason::kInputStale;
    return decision;
  }

  decision.output_twist =
      ApplyDynamicSpeedLimit(request.input_twist, request.dynamic_speed_limit_mps,
                             request.dynamic_angular_limit_radps);
  decision.stop_reason = CmdVelStopReason::kNone;
  return decision;
}

enum class MotionClockDomain : std::uint8_t {
  kUnknown = 0,
  kMonotonic = 1,
  kRosSimTime = 2,
};

struct StampedMotionCommandInput {
  std::uint64_t motion_epoch = 0;
  std::int64_t stamp_ns = 0;
  std::uint8_t clock_domain = 0;
  std::string source_id;
  geometry_msgs::msg::Twist twist;
};

struct StampedMotionEvalConfig {
  std::uint64_t active_motion_epoch = 0;
  std::uint8_t expected_clock_domain = static_cast<std::uint8_t>(MotionClockDomain::kMonotonic);
  std::int64_t now_ns = 0;
  std::int64_t max_age_ns = 500LL * 1000000LL;
  std::int64_t max_future_skew_ns = 100LL * 1000000LL;
  std::int64_t last_accepted_stamp_ns = 0;
  bool has_last_accepted_stamp = false;
  bool cancel_pending = false;
};

enum class StampedMotionRejectReason {
  kAccepted,
  kInactiveEpoch,
  kEpochMismatch,
  kCancelPending,
  kClockDomainMismatch,
  kStale,
  kFutureSkew,
  kClockJumpBack,
};

struct StampedMotionEvalResult {
  bool accepted = false;
  StampedMotionRejectReason reason = StampedMotionRejectReason::kInactiveEpoch;
  geometry_msgs::msg::Twist output_twist;
};

inline StampedMotionEvalResult EvaluateStampedMotionCommand(
    const StampedMotionCommandInput& cmd, const StampedMotionEvalConfig& config) {
  StampedMotionEvalResult result;
  result.output_twist = MakeZeroTwist();
  if (config.cancel_pending) {
    result.reason = StampedMotionRejectReason::kCancelPending;
    return result;
  }
  if (config.active_motion_epoch == 0U) {
    result.reason = StampedMotionRejectReason::kInactiveEpoch;
    return result;
  }
  if (cmd.motion_epoch == 0U || cmd.motion_epoch != config.active_motion_epoch) {
    result.reason = StampedMotionRejectReason::kEpochMismatch;
    return result;
  }
  if (cmd.clock_domain == static_cast<std::uint8_t>(MotionClockDomain::kUnknown) ||
      config.expected_clock_domain == static_cast<std::uint8_t>(MotionClockDomain::kUnknown) ||
      cmd.clock_domain != config.expected_clock_domain) {
    result.reason = StampedMotionRejectReason::kClockDomainMismatch;
    return result;
  }
  if (config.has_last_accepted_stamp && cmd.stamp_ns < config.last_accepted_stamp_ns) {
    result.reason = StampedMotionRejectReason::kClockJumpBack;
    return result;
  }
  if (cmd.stamp_ns > config.now_ns) {
    const std::int64_t skew_ns = cmd.stamp_ns - config.now_ns;
    if (skew_ns > config.max_future_skew_ns) {
      result.reason = StampedMotionRejectReason::kFutureSkew;
      return result;
    }
  } else {
    const std::int64_t age_ns = config.now_ns - cmd.stamp_ns;
    if (age_ns > config.max_age_ns) {
      result.reason = StampedMotionRejectReason::kStale;
      return result;
    }
  }
  result.accepted = true;
  result.reason = StampedMotionRejectReason::kAccepted;
  result.output_twist = cmd.twist;
  return result;
}

struct HealthSpeedCapInput {
  std::uint64_t monitor_generation = 0;
  std::string monitor_instance_id;
  std::uint64_t msg_seq = 0;
  std::int64_t valid_until_mono_ns = 0;
  double max_linear_mps = 0.0;
  double max_angular_radps = 0.0;
  bool stop_new_dispatch = false;
  bool telemetry_stale = false;
  bool healthy = false;
  std::int64_t runq_sample_mono_ns = 0;
  std::int64_t net_sample_mono_ns = 0;
};

struct LatchedHealthSpeedCapState {
  bool has_received = false;
  bool latched = false;
  bool expired = false;
  std::uint64_t active_generation = 0;
  std::uint64_t last_msg_seq = 0;
  std::int64_t valid_until_mono_ns = 0;
  double latched_linear_mps = 0.0;
  double latched_angular_radps = 0.0;
  double fallback_linear_mps = 0.15;
  double fallback_angular_radps = 0.30;
  bool stop_new_dispatch = false;
  std::uint32_t consecutive_recover_windows = 0;
  std::int64_t last_recover_runq_sample_ns = 0;
  std::int64_t last_recover_net_sample_ns = 0;
};

inline void ApplyHealthCapExpiredFallback(LatchedHealthSpeedCapState& state) {
  state.expired = true;
  state.latched = true;
  state.stop_new_dispatch = true;
  const double fallback_lin =
      (state.fallback_linear_mps > 0.0) ? state.fallback_linear_mps : 0.15;
  const double fallback_ang =
      (state.fallback_angular_radps > 0.0) ? state.fallback_angular_radps : 0.30;
  state.latched_linear_mps = (state.latched_linear_mps > 0.0)
                                 ? std::min(state.latched_linear_mps, fallback_lin)
                                 : fallback_lin;
  state.latched_angular_radps = (state.latched_angular_radps > 0.0)
                                    ? std::min(state.latched_angular_radps, fallback_ang)
                                    : fallback_ang;
  state.consecutive_recover_windows = 0;
  state.last_recover_runq_sample_ns = 0;
  state.last_recover_net_sample_ns = 0;
}

inline bool UpdateLatchedHealthSpeedCap(
    LatchedHealthSpeedCapState& state, const HealthSpeedCapInput* msg,
    const std::int64_t now_mono_ns, const std::uint32_t recover_windows_required = 5U) {
  if (state.has_received && now_mono_ns > state.valid_until_mono_ns) {
    ApplyHealthCapExpiredFallback(state);
  }
  if (msg == nullptr) {
    return state.has_received;
  }

  if (msg->monitor_generation == 0U) {
    return false;
  }
  if (state.has_received) {
    if (msg->monitor_generation < state.active_generation) {
      return false;
    }
    if (msg->monitor_generation == state.active_generation &&
        msg->msg_seq <= state.last_msg_seq) {
      return false;
    }
  }

  const bool generation_changed =
      !state.has_received || msg->monitor_generation > state.active_generation;
  state.has_received = true;
  state.active_generation = msg->monitor_generation;
  state.last_msg_seq = msg->msg_seq;
  state.valid_until_mono_ns = msg->valid_until_mono_ns;
  if (generation_changed) {
    state.consecutive_recover_windows = 0;
    state.last_recover_runq_sample_ns = 0;
    state.last_recover_net_sample_ns = 0;
  }

  const bool degraded = !msg->healthy || msg->telemetry_stale || msg->stop_new_dispatch;
  if (degraded) {
    state.latched = true;
    if (msg->max_linear_mps > 0.0) {
      state.latched_linear_mps = (state.latched_linear_mps > 0.0)
                                     ? std::min(state.latched_linear_mps, msg->max_linear_mps)
                                     : msg->max_linear_mps;
    }
    if (msg->max_angular_radps > 0.0) {
      state.latched_angular_radps =
          (state.latched_angular_radps > 0.0)
              ? std::min(state.latched_angular_radps, msg->max_angular_radps)
              : msg->max_angular_radps;
    }
    state.stop_new_dispatch = state.stop_new_dispatch || msg->stop_new_dispatch;
    state.consecutive_recover_windows = 0;
    state.last_recover_runq_sample_ns = 0;
    state.last_recover_net_sample_ns = 0;
  }

  if (now_mono_ns > msg->valid_until_mono_ns) {
    ApplyHealthCapExpiredFallback(state);
    return true;
  }
  state.expired = false;

  if (!degraded && state.latched) {
    const bool all_metrics_advanced =
        msg->runq_sample_mono_ns > 0 && msg->net_sample_mono_ns > 0 &&
        msg->runq_sample_mono_ns > state.last_recover_runq_sample_ns &&
        msg->net_sample_mono_ns > state.last_recover_net_sample_ns;
    if (all_metrics_advanced) {
      state.last_recover_runq_sample_ns = msg->runq_sample_mono_ns;
      state.last_recover_net_sample_ns = msg->net_sample_mono_ns;
      ++state.consecutive_recover_windows;
      const std::uint32_t required = std::max<std::uint32_t>(1U, recover_windows_required);
      if (state.consecutive_recover_windows >= required) {
        state.latched = false;
        state.latched_linear_mps = 0.0;
        state.latched_angular_radps = 0.0;
        state.stop_new_dispatch = false;
        state.consecutive_recover_windows = 0;
      }
    }
  }
  return true;
}

}  // namespace robot_teleop
