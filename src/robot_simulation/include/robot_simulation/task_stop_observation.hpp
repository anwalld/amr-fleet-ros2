#pragma once

#include <cmath>
#include <optional>

namespace robot_simulation {

class TaskStopObservation {
 public:
  void Reset() { start_.reset(); }

  bool Observe(const double now, const double x, const double y, const double yaw = 0.0) {
    if (!std::isfinite(now) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(yaw)) {
      Reset();
      return false;
    }
    constexpr double kFullTurn = 6.283185307179586;
    const double heading = std::remainder(yaw, kFullTurn);
    if (!start_ || now <= last_sample_ || now - last_sample_ > 0.2 ||
        std::hypot(x - start_x_, y - start_y_) > 0.001 ||
        std::abs(std::remainder(heading - start_yaw_, kFullTurn)) > 0.02) {
      start_ = now;
      start_x_ = x;
      start_y_ = y;
      start_yaw_ = heading;
    }
    last_sample_ = now;
    return now - *start_ >= 1.0;
  }

 private:
  std::optional<double> start_;
  double last_sample_ = 0.0;
  double start_x_ = 0.0;
  double start_y_ = 0.0;
  double start_yaw_ = 0.0;
};

}  // namespace robot_simulation
