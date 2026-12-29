#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace robot_tasks {

struct MissionWaypoint {
  double x = 0.0;
  double y = 0.0;
  double yaw = 0.0;
};

struct MissionProfile {
  std::string mission_id;
  std::string frame_id = "map";
  bool loop = false;
  std::vector<MissionWaypoint> waypoints;
  std::string workflow_order_id;
  std::string batch_id;
  std::string order_id;
  bool ownership_ambiguous = false;
};

std::optional<MissionProfile> LoadMissionProfile(const std::filesystem::path& path);
bool ValidateMissionProfile(const MissionProfile& profile, std::string* message);

}  // namespace robot_tasks

