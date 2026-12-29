#include "robot_hardware/chassis_system_adapter.hpp"

#include <algorithm>
#include <cmath>
#include <optional>
#include <stdexcept>
#include <utility>

namespace robot_hardware {

bool ValidateChassisSystemAdapterConfig(
    const ChassisSystemAdapterConfig& config, std::string* error) {
  const auto fail = [error](const std::string& message) {
    if (error != nullptr) {
      *error = message;
    }
    return false;
  };
  if (config.calibration_profile.empty()) {
    return fail("calibration_profile must not be empty");
  }
  for (const auto& value : {
           std::pair{"wheel_diameter_m", config.wheel_diameter_m},
           std::pair{"wheel_base_m", config.wheel_base_m},
           std::pair{"track_width_m", config.track_width_m},
           std::pair{"left_encoder_scale", config.left_encoder_scale},
           std::pair{"right_encoder_scale", config.right_encoder_scale},
           std::pair{"fallback_battery_voltage", config.fallback_battery_voltage},
       }) {
    if (!std::isfinite(value.second) || value.second <= 0.0) {
      return fail(std::string(value.first) + " must be a finite positive value");
    }
  }
  if ((config.left_direction_sign != -1 && config.left_direction_sign != 1) ||
      (config.right_direction_sign != -1 && config.right_direction_sign != 1)) {
    return fail("wheel direction signs must be either -1 or 1");
  }
  if (config.left_encoder_scale != 1.0 || config.right_encoder_scale != 1.0 ||
      config.left_direction_sign != 1 || config.right_direction_sign != 1) {
    return fail(
        "non-identity encoder scale or direction is not supported because the current "
        "backends expose body-frame odometry rather than raw wheel encoders");
  }
  if (config.odom_timeout_ms <= 0) {
    return fail("odom_timeout_ms must be a positive integer");
  }
  if (config.odom_fault_timeout_ms < config.odom_timeout_ms) {
    return fail("odom_fault_timeout_ms must be greater than or equal to odom_timeout_ms");
  }
  if (error != nullptr) {
    error->clear();
  }
  return true;
}

ChassisSystemAdapter::ChassisSystemAdapter(
    std::unique_ptr<ChassisBackend> backend, ChassisSystemAdapterConfig config,
    MonotonicClock clock)
    : backend_(std::move(backend)),
      config_(std::move(config)),
      clock_(clock ? std::move(clock) : []() { return std::chrono::steady_clock::now(); }) {
  if (!backend_) {
    throw std::invalid_argument("ChassisSystemAdapter requires a backend");
  }
  std::string validation_error;
  if (!ValidateChassisSystemAdapterConfig(config_, &validation_error)) {
    throw std::invalid_argument("invalid chassis calibration: " + validation_error);
  }
  config_.kinematics_model = NormalizeKinematicsModel(config_.kinematics_model);
  state_.backend_name = backend_->Name();
  state_.battery_voltage = config_.fallback_battery_voltage;
}

std::string ChassisSystemAdapter::BackendName() const { return backend_->Name(); }

bool ChassisSystemAdapter::Open(std::string* error) {
  const bool opened = backend_->Open(error);
  RefreshOpenState();
  if (opened) {
    Reactivate();
    if (BackendName() == "mock") {
      state_.connected = true;
      state_.odom_valid = true;
      state_.odom_integrable = true;
    }
  }
  return opened;
}

void ChassisSystemAdapter::Close() {
  backend_->Close();
  RefreshOpenState();
  state_.connected = false;
  state_.odom_valid = false;
  state_.odom_integrable = false;
  FreezeVelocityFeedback();
}

void ChassisSystemAdapter::Reactivate() {
  activation_stamp_ = clock_();
  has_activation_stamp_ = true;
  has_valid_odom_ = false;
  odom_fault_latched_ = false;
  state_.odom_valid = (BackendName() == "mock" && state_.backend_open);
  state_.odom_timed_out = false;
  state_.odom_fault_latched = false;
  state_.odom_integrable = (BackendName() == "mock" && state_.backend_open);
  state_.odom_age_ms = -1;
  if (BackendName() != "mock") {
    FreezeVelocityFeedback();
  }
}

bool ChassisSystemAdapter::IsOpen() const { return backend_->IsOpen(); }

void ChassisSystemAdapter::SetKinematicsModel(const std::string& model) {
  config_.kinematics_model = NormalizeKinematicsModel(model);
}

bool ChassisSystemAdapter::Write(const ChassisCommand& command, std::string* error) {
  RefreshOpenState();
  if (!state_.backend_open) {
    if (error != nullptr) {
      *error = "chassis backend is not open";
    }
    return false;
  }

  const ChassisCommand normalized = NormalizeCommand(command);
  if (!backend_->WriteCommand(normalized, error)) {
    return false;
  }
  command_ = normalized;
  return true;
}

bool ChassisSystemAdapter::Read(
    const double period_seconds, ChassisSystemState* state, std::string* error) {
  RefreshOpenState();
  if (!state_.backend_open) {
    if (state != nullptr) {
      *state = state_;
    }
    if (error != nullptr) {
      *error = "chassis backend is not open";
    }
    return false;
  }

  bool ok = true;
  if (BackendName() == "mock") {
    IntegrateMock(period_seconds);
    state_.connected = true;
    state_.odom_valid = true;
    state_.odom_timed_out = false;
    state_.odom_fault_latched = false;
    state_.odom_integrable = true;
    state_.odom_age_ms = 0;
  } else {
    const auto now = clock_();
    if (!has_activation_stamp_) {
      activation_stamp_ = now;
      has_activation_stamp_ = true;
    }
    bool odom_recovered = false;
    ok = ReadBackendPackets(now, &odom_recovered, error);
    EvaluateOdometryFreshness(now, odom_recovered, error);
  }

  if (state != nullptr) {
    *state = state_;
  }
  return ok && state_.connected && !state_.odom_fault_latched;
}

const ChassisSystemState& ChassisSystemAdapter::State() const { return state_; }

void ChassisSystemAdapter::ResetOdometry() {
  state_.x_m = 0.0;
  state_.y_m = 0.0;
  state_.yaw_rad = 0.0;
}

ChassisCommand ChassisSystemAdapter::NormalizeCommand(const ChassisCommand& command) const {
  ChassisCommand normalized = command;
  if (config_.kinematics_model != "mecanum") {
    normalized.linear_y_mps = 0.0;
  }
  return normalized;
}

void ChassisSystemAdapter::IntegrateMock(const double period_seconds) {
  PlanarPose pose{state_.x_m, state_.y_m, state_.yaw_rad};
  pose = IntegratePlanarMotion(pose, command_, std::max(0.0, period_seconds));
  state_.x_m = pose.x_m;
  state_.y_m = pose.y_m;
  state_.yaw_rad = pose.yaw_rad;
  state_.linear_x_mps = command_.linear_x_mps;
  state_.linear_y_mps = command_.linear_y_mps;
  state_.angular_z_radps = command_.angular_z_radps;
  state_.wheel_speeds = EstimateWheelSpeeds(
      command_, config_.kinematics_model, config_.wheel_diameter_m, config_.wheel_base_m,
      config_.track_width_m);
}

bool ChassisSystemAdapter::ReadBackendPackets(
    const std::chrono::steady_clock::time_point now, bool* odom_recovered, std::string* error) {
  if (error != nullptr) {
    error->clear();
  }
  const std::optional<std::string> bytes = backend_->Read(error);
  if (!bytes.has_value()) {
    return error == nullptr || error->empty();
  }

  if (config_.protocol == "mick_binary") {
    binary_stream_.Append(*bytes);
    if (binary_stream_.Overflowed()) {
      binary_stream_.ClearOverflow();
      if (error != nullptr) {
        *error = "cleared oversized chassis binary receive buffer";
      }
      return false;
    }
    for (const auto& packet : binary_stream_.DrainPackets()) {
      ApplyPacket(packet, now, odom_recovered);
    }
    if (binary_stream_.InvalidFrameCount() > 0) {
      binary_stream_.ClearInvalidFrameCount();
      if (error != nullptr) {
        *error = "ignored malformed Mick binary frame";
      }
      return false;
    }
    return true;
  }

  text_stream_.Append(*bytes);
  if (text_stream_.Overflowed()) {
    text_stream_.ClearOverflow();
    if (error != nullptr) {
      *error = "cleared oversized chassis receive buffer";
    }
    return false;
  }
  for (const auto& packet : text_stream_.DrainPackets()) {
    ApplyPacket(packet, now, odom_recovered);
  }
  if (text_stream_.InvalidLineCount() > 0) {
    text_stream_.ClearInvalidLineCount();
    if (error != nullptr) {
      *error = "ignored malformed chassis packet line";
    }
    return false;
  }
  return true;
}

void ChassisSystemAdapter::ApplyPacket(
    const ChassisPacket& packet, const std::chrono::steady_clock::time_point now,
    bool* odom_recovered) {
  if (packet.kind == ChassisPacketKind::kOdometry) {
    ++state_.packet_sequence;
    state_.connected = true;
    // A delayed read may already contain fresh odometry. Check the old baseline
    // before replacing it, even if no intervening read observed the timeout.
    EvaluateOdometryFreshness(now, false, nullptr);
    if (odom_fault_latched_) {
      return;
    }
    const auto& odom = packet.odometry;
    state_.x_m = odom.x_m;
    state_.y_m = odom.y_m;
    state_.yaw_rad = odom.yaw_rad;
    state_.linear_x_mps = odom.linear_x_mps;
    state_.linear_y_mps = 0.0;
    state_.angular_z_radps = odom.angular_z_radps;
    ChassisCommand measured;
    measured.linear_x_mps = odom.linear_x_mps;
    measured.angular_z_radps = odom.angular_z_radps;
    state_.wheel_speeds = EstimateWheelSpeeds(
        measured, config_.kinematics_model, config_.wheel_diameter_m, config_.wheel_base_m,
        config_.track_width_m);
    if (odom.battery_voltage.has_value()) {
      state_.battery_voltage = *odom.battery_voltage;
    }
    if (!has_valid_odom_ || state_.odom_timed_out) {
      if (odom_recovered != nullptr) {
        *odom_recovered = true;
      }
    }
    has_valid_odom_ = true;
    last_valid_odom_stamp_ = now;
    ++state_.odom_packet_sequence;
    return;
  }

  if (!packet.state.status.empty()) {
    state_.hardware_status = packet.state.status;
  }
  if (packet.state.battery_voltage.has_value()) {
    state_.battery_voltage = *packet.state.battery_voltage;
  }
  ++state_.packet_sequence;
  state_.connected = true;
}

void ChassisSystemAdapter::FreezeVelocityFeedback() {
  state_.linear_x_mps = 0.0;
  state_.linear_y_mps = 0.0;
  state_.angular_z_radps = 0.0;
  state_.wheel_speeds = WheelSpeeds{};
}

void ChassisSystemAdapter::EvaluateOdometryFreshness(
    const std::chrono::steady_clock::time_point now, const bool odom_recovered,
    std::string* error) {
  if (odom_fault_latched_) {
    FreezeVelocityFeedback();
    state_.odom_valid = false;
    state_.odom_timed_out = true;
    state_.odom_fault_latched = true;
    state_.odom_integrable = false;
    if (has_valid_odom_) {
      state_.odom_age_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                               now - last_valid_odom_stamp_)
                               .count();
    } else {
      state_.odom_age_ms = -1;
    }
    if (error != nullptr && error->empty()) {
      *error = "chassis odometry fault latched; reactivation required";
    }
    return;
  }

  if (!has_valid_odom_) {
    const auto startup_elapsed_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(now - activation_stamp_).count();
    FreezeVelocityFeedback();
    state_.odom_valid = false;
    state_.odom_integrable = false;
    state_.odom_age_ms = -1;
    if (config_.latch_fault_before_first_odom &&
        startup_elapsed_ms > config_.odom_fault_timeout_ms) {
      odom_fault_latched_ = true;
      state_.odom_timed_out = true;
      state_.odom_fault_latched = true;
      if (error != nullptr && error->empty()) {
        *error = "chassis odometry startup grace expired; fault latched";
      }
      return;
    }
    state_.odom_timed_out = (startup_elapsed_ms > config_.odom_timeout_ms);
    state_.odom_fault_latched = false;
    if (state_.odom_timed_out && error != nullptr && error->empty()) {
      *error = "chassis odometry not yet received within timeout";
    }
    return;
  }

  const auto age_ms =
      std::chrono::duration_cast<std::chrono::milliseconds>(now - last_valid_odom_stamp_).count();
  state_.odom_age_ms = age_ms;
  if (age_ms <= config_.odom_timeout_ms) {
    state_.odom_valid = true;
    state_.odom_timed_out = false;
    state_.odom_fault_latched = false;
    state_.odom_integrable = !odom_recovered;
    return;
  }

  FreezeVelocityFeedback();
  state_.odom_valid = false;
  state_.odom_timed_out = true;
  state_.odom_integrable = false;
  if (age_ms > config_.odom_fault_timeout_ms) {
    odom_fault_latched_ = true;
    state_.odom_fault_latched = true;
    if (error != nullptr && error->empty()) {
      *error = "chassis odometry persistent loss; fault latched";
    }
    return;
  }

  state_.odom_fault_latched = false;
  if (error != nullptr && error->empty()) {
    *error = "chassis odometry timed out";
  }
}

void ChassisSystemAdapter::RefreshOpenState() {
  state_.backend_name = backend_->Name();
  state_.backend_open = backend_->IsOpen();
  if (!state_.backend_open) {
    state_.connected = false;
  }
}

}  // namespace robot_hardware
