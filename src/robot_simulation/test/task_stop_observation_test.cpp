#include "robot_simulation/task_stop_observation.hpp"

#include <gtest/gtest.h>

namespace robot_simulation {
namespace {

TEST(TaskStopObservationTest, RequiresOneSecondOfFreshStationarySamples) {
  TaskStopObservation observation;
  for (int i = 0; i < 10; ++i) {
    EXPECT_FALSE(observation.Observe(i * 0.1, 1.0, 2.0));
  }
  EXPECT_TRUE(observation.Observe(1.0, 1.0, 2.0));
}

TEST(TaskStopObservationTest, TraversalGapAndResetStartANewWindow) {
  TaskStopObservation observation;
  for (int i = 0; i < 10; ++i) {
    EXPECT_FALSE(observation.Observe(i * 0.1, 1.0, 2.0));
  }
  EXPECT_FALSE(observation.Observe(1.0, 1.002, 2.0));
  EXPECT_FALSE(observation.Observe(1.3, 1.002, 2.0));
  for (int i = 14; i < 23; ++i) {
    EXPECT_FALSE(observation.Observe(i * 0.1, 1.002, 2.0));
  }
  observation.Reset();
  EXPECT_FALSE(observation.Observe(2.3, 1.002, 2.0));
}

TEST(TaskStopObservationTest, InvalidSamplesAndRotationRestartTheWindow) {
  TaskStopObservation observation;
  constexpr double kPi = 3.141592653589793;
  for (int i = 0; i < 10; ++i) {
    EXPECT_FALSE(observation.Observe(i * 0.1, 0, 0, kPi - 0.005));
  }
  EXPECT_TRUE(observation.Observe(1.0, 0, 0, -kPi + 0.005));
  EXPECT_FALSE(observation.Observe(1.1, 0, 0, -kPi + 0.03));
  const double nan = std::nan("");
  const double inf = HUGE_VAL;
  EXPECT_FALSE(observation.Observe(nan, 0, 0, 0));
  EXPECT_FALSE(observation.Observe(1.2, inf, 0, 0));
  EXPECT_FALSE(observation.Observe(1.3, 0, nan, 0));
  EXPECT_FALSE(observation.Observe(1.4, 0, 0, inf));
  for (int i = 15; i < 25; ++i) {
    EXPECT_FALSE(observation.Observe(i * 0.1, 0, 0, 0));
  }
  EXPECT_TRUE(observation.Observe(2.5, 0, 0, 0));
}

}  // namespace
}  // namespace robot_simulation
