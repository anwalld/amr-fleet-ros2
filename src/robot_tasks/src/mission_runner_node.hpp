#pragma once

#include <charconv>
#include <chrono>
#include <cmath>
#include <algorithm>
#include <functional>
#include <cctype>
#include <cstddef>
#include <filesystem>
#include <cstdint>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <unordered_map>
#include <utility>
#include <vector>

#include "ament_index_cpp/get_package_share_directory.hpp"
#include "geometry_msgs/msg/pose_stamped.hpp"
#include "geometry_msgs/msg/pose_with_covariance_stamped.hpp"
#include "nav2_msgs/action/compute_path_to_pose.hpp"
#include "nav_msgs/msg/path.hpp"
#include "rclcpp/executors/single_threaded_executor.hpp"
#include "rclcpp/rclcpp.hpp"
#include "rclcpp_action/rclcpp_action.hpp"
#include "robot_interfaces/action/navigate_sequence.hpp"
#include "robot_interfaces/msg/chassis_state.hpp"
#include "robot_interfaces/msg/localization_health.hpp"
#include "robot_interfaces/msg/payload_state.hpp"
#include "robot_interfaces/msg/robot_state.hpp"
#include "robot_interfaces/msg/safety_state.hpp"
#include "robot_interfaces_business/srv/cancel_workflow.hpp"
#include "robot_interfaces_business/srv/confirm_dropoff.hpp"
#include "robot_interfaces_business/srv/confirm_pick.hpp"
#include "robot_interfaces_business/srv/get_operator_snapshot.hpp"
#include "robot_interfaces_business/srv/get_order_fulfillment_status.hpp"
#include "robot_interfaces_business/srv/get_workflow_status.hpp"
#include "robot_interfaces_business/srv/list_business_order_types.hpp"
#include "robot_interfaces_business/srv/list_scenario_tasks.hpp"
#include "robot_interfaces_business/srv/list_scenario_workflows.hpp"
#include "robot_interfaces_business/srv/pause_workflow.hpp"
#include "robot_interfaces_business/srv/report_short_pick.hpp"
#include "robot_interfaces_business/srv/resume_workflow.hpp"
#include "robot_interfaces_business/srv/submit_business_order.hpp"
#include "robot_interfaces_business/srv/submit_milk_run.hpp"
#include "robot_interfaces_business/srv/submit_order.hpp"
#include "robot_interfaces_business/srv/submit_picking_wave.hpp"
#include "robot_interfaces_business/srv/submit_replenishment_order.hpp"
#include "robot_interfaces_business/srv/submit_scenario_task.hpp"
#include "robot_interfaces_business/srv/submit_scenario_workflow.hpp"
#include "robot_interfaces_business/srv/submit_transport_order.hpp"
#include "robot_interfaces_business/srv/submit_vda5050_order.hpp"
#include "robot_interfaces_facility/srv/confirm_load.hpp"
#include "robot_interfaces_facility/srv/confirm_station_action.hpp"
#include "robot_interfaces_facility/srv/confirm_unload.hpp"
#include "robot_interfaces_facility/srv/execute_facility_action.hpp"
#include "robot_interfaces_facility/srv/execute_top_module_action.hpp"
#include "robot_interfaces_facility/srv/get_door_state.hpp"
#include "robot_interfaces_facility/srv/get_lift_state.hpp"
#include "robot_interfaces_facility/srv/get_pending_confirmations.hpp"
#include "robot_interfaces_facility/srv/list_facility_resources.hpp"
#include "robot_interfaces_facility/srv/reject_station_action.hpp"
#include "robot_interfaces_facility/srv/release_facility_resource.hpp"
#include "robot_interfaces_facility/srv/release_lift_session.hpp"
#include "robot_interfaces_facility/srv/request_lift_session.hpp"
#include "robot_interfaces_facility/srv/request_station_confirmation.hpp"
#include "robot_interfaces_facility/srv/reserve_facility_resource.hpp"
#include "robot_interfaces_facility/srv/set_payload_loaded.hpp"
#include "robot_interfaces_fleet/srv/control_remote_fleet_task.hpp"
#include "robot_interfaces_fleet/srv/list_fleet_robots.hpp"
#include "robot_interfaces_fleet/srv/preview_fleet_station_task.hpp"
#include "robot_interfaces_fleet/srv/submit_fleet_station_task.hpp"
#include "robot_interfaces_fleet/srv/update_fleet_robot_state.hpp"
#include "robot_interfaces_fleet/srv/update_remote_task_state.hpp"
#include "robot_interfaces_fleet/srv/list_remote_tasks.hpp"
#include "robot_interfaces_mission/srv/release_mission_dispatch_hold.hpp"
#include "robot_interfaces_mission/srv/set_sequence_pause.hpp"
#include "robot_interfaces_mission/srv/cancel_queued_mission.hpp"
#include "robot_interfaces_mission/srv/cancel_station_order_batch.hpp"
#include "robot_interfaces_mission/srv/enqueue_mission.hpp"
#include "robot_interfaces_mission/srv/estimate_mission_cost.hpp"
#include "robot_interfaces_mission/srv/estimate_station_sequence.hpp"
#include "robot_interfaces_mission/srv/estimate_station_transport.hpp"
#include "robot_interfaces_mission/srv/get_dock_state.hpp"
#include "robot_interfaces_mission/srv/get_mission_recovery_state.hpp"
#include "robot_interfaces_mission/srv/list_docks.hpp"
#include "robot_interfaces_mission/srv/list_mission_events.hpp"
#include "robot_interfaces_mission/srv/list_station_routes.hpp"
#include "robot_interfaces_mission/srv/list_stations.hpp"
#include "robot_interfaces_mission/srv/preempt_mission.hpp"
#include "robot_interfaces_mission/srv/reprioritize_batch.hpp"
#include "robot_interfaces_mission/srv/reprioritize_queued_mission.hpp"
#include "robot_interfaces_mission/srv/request_charging.hpp"
#include "robot_interfaces_mission/srv/request_docking.hpp"
#include "robot_interfaces_mission/srv/request_opportunity_charging.hpp"
#include "robot_interfaces_mission/srv/request_undocking.hpp"
#include "robot_interfaces_mission/srv/submit_station_order_batch.hpp"
#include "robot_interfaces_mission/srv/submit_station_sequence_task.hpp"
#include "robot_interfaces_mission/srv/submit_station_transport_order.hpp"
#include "robot_interfaces_navigation/msg/health_speed_cap.hpp"
#include "robot_interfaces_navigation/srv/clear_obstacle_blockage.hpp"
#include "robot_interfaces_navigation/srv/report_obstacle_blockage.hpp"
#include "robot_interfaces_navigation/srv/request_relocalization.hpp"
#include "robot_interfaces_navigation/srv/set_dynamic_speed_limit.hpp"
#include "robot_interfaces_navigation/srv/set_initial_pose_from_station.hpp"
#include "robot_navigation/zone_catalog.hpp"
#include "action_msgs/msg/goal_status_array.hpp"
#include "action_msgs/srv/cancel_goal.hpp"
#include "robot_tasks/action_lifecycle_manager.hpp"
#include "robot_tasks/motion_epoch_sync.hpp"
#include "robot_tasks/mission_restart_store.hpp"
#include "robot_tasks/business_order_catalog.hpp"
#include "robot_tasks/dock_catalog.hpp"
#include "robot_tasks/docking_workflow.hpp"
#include "robot_tasks/facility_catalog.hpp"
#include "robot_tasks/facility_reservation.hpp"
#include "robot_tasks/facility_workflow.hpp"
#include "robot_tasks/fleet_catalog.hpp"
#include "robot_tasks/fleet_runtime_state.hpp"
#include "robot_tasks/fulfillment_workflow.hpp"
#include "robot_tasks/mission_charging_workflow.hpp"
#include "robot_tasks/mission_context.hpp"
#include "robot_tasks/mission_event_log.hpp"
#include "robot_tasks/mission_estimator.hpp"
#include "robot_tasks/mission_localization_workflow.hpp"
#include "robot_tasks/mission_preflight.hpp"
#include "robot_tasks/mission_profile.hpp"
#include "robot_tasks/mission_profile_builders.hpp"
#include "robot_tasks/mission_queue_behavior_tree.hpp"
#include "robot_tasks/mission_queue.hpp"
#include "robot_tasks/mission_recovery_behavior_tree.hpp"
#include "robot_tasks/mission_recovery_policy.hpp"
#include "robot_tasks/pause_state.hpp"
#include "robot_tasks/mission_resource_cleanup_behavior_tree.hpp"
#include "robot_tasks/mission_resource_cleanup.hpp"
#include "robot_tasks/mission_result_behavior_tree.hpp"
#include "robot_tasks/mission_result_workflow.hpp"
#include "robot_tasks/mission_runtime_behavior_tree.hpp"
#include "robot_tasks/mission_safety_workflow.hpp"
#include "robot_tasks/operator_snapshot.hpp"
#include "robot_tasks/payload_workflow.hpp"
#include "robot_tasks/queued_mission_start_behavior_tree.hpp"
#include "robot_tasks/sanitize_id.hpp"
#include "robot_tasks/scenario_catalog.hpp"
#include "robot_tasks/sequence_cancel.hpp"
#include "robot_tasks/station_confirmation_workflow.hpp"
#include "robot_tasks/station_sequence_workflow.hpp"
#include "robot_tasks/station_catalog.hpp"
#include "robot_tasks/station_transport_workflow.hpp"
#include "robot_tasks/submit_order_behavior_tree.hpp"
#include "robot_tasks/submit_order_router.hpp"
#include "robot_tasks/traffic_reservation.hpp"
#include "robot_tasks/traffic_service.hpp"
#include "robot_tasks/workflow_control.hpp"
#include "std_srvs/srv/trigger.hpp"

using NavigateSequence = robot_interfaces::action::NavigateSequence;
using GoalHandleNavigateSequence = rclcpp_action::ClientGoalHandle<NavigateSequence>;
using ComputePathToPose = nav2_msgs::action::ComputePathToPose;

namespace mission_runner_detail {

struct RestartSequences {
  std::uint64_t fleet = 0;
  std::uint64_t queue = 0;
};

inline RestartSequences RecoveredSequences(const robot_tasks::MissionRestartSnapshot& snapshot) {
  RestartSequences next;
  // Saturation reserves UINT64_MAX as the exhausted marker and prevents wraparound.
  const auto advance = [](std::uint64_t& current, const std::uint64_t used) {
    const auto max = std::numeric_limits<std::uint64_t>::max();
    current = std::max(current, used == max ? max : used + 1);
  };
  const auto fleet_id = [&](const std::string_view id, const std::string_view prefix) {
    if (id.substr(0, prefix.size()) != prefix || id.size() == prefix.size()) {
      return;
    }
    const auto suffix = id.substr(prefix.size());
    std::uint64_t value;
    const auto parsed = std::from_chars(suffix.data(), suffix.data() + suffix.size(), value);
    if (parsed.ec == std::errc{} && parsed.ptr == suffix.data() + suffix.size()) {
      advance(next.fleet, value);
    }
  };
  for (const auto& entry : snapshot.remote_tasks) {
    fleet_id(entry.first, "fleet_task_");
  }
  for (const auto& queued : snapshot.queue) {
    advance(next.queue, queued.sequence);
    fleet_id(queued.profile.mission_id, "station_order_fleet_fleet_task_");
  }
  return next;
}

}  // namespace mission_runner_detail

class MissionRunnerNode final : public rclcpp::Node {
 public:
  MissionRunnerNode();

 private:
  static robot_tasks::MissionActionResultCode ToMissionActionResultCode(
      const GoalHandleNavigateSequence::WrappedResult& result);
  static bool IsCancelledResult(const GoalHandleNavigateSequence::WrappedResult& result);
  static geometry_msgs::msg::PoseStamped PoseStampedFromWaypoint(
      const robot_tasks::MissionWaypoint& waypoint, const std::string& frame_id,
      const rclcpp::Time& stamp);
  static geometry_msgs::msg::Quaternion QuaternionFromYaw(double yaw);

  using QueuedMission = robot_tasks::QueuedMission;
  using DockRuntimeState = robot_tasks::DockingRuntimeState;
  using StationConfirmation = robot_tasks::StationConfirmationRuntimeState;
  using FulfillmentOrder = robot_tasks::FulfillmentOrderRuntimeState;

  using RemoteTaskState = robot_tasks::RemoteFleetTaskState;

  struct StationTransportExecutionRecord {
    robot_tasks::StationTransportRuntimeState state;
    robot_tasks::MissionProfile pickup_profile;
    robot_tasks::MissionProfile dropoff_profile;
    // rolling：当前这一程（取货 / 卸货）的站点路径，leg_path[0] 是出发站（可能为空 =
    // 位置未知，直接开往下一站）；leg_index 指向下一个要去的站。
    int priority = 0;
    std::vector<std::string> leg_path;
    std::size_t leg_index = 1;
    bool waiting_route = false;
  };

  struct StationTransportDispatchContext {
    std::string mission_id;
    robot_tasks::StationTransportLeg leg = robot_tasks::StationTransportLeg::kNone;
    std::uint64_t dispatch_token = 0;
  };

  bool RunnerBusy() const;

  std::string ActiveMissionId() const;

  bool HasPendingStationTransport() const;

  void RequestPendingStationTransportStartAfterPayloadCleared();

  StationTransportExecutionRecord* FindActiveStationTransport();

  const StationTransportExecutionRecord* FindActiveStationTransport() const;

  void LoadProfile(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void StartMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void EnqueueMission(
      const std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Response>& response);

  void CancelQueuedMission(
      const std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Response>& response);

  bool MissionBelongsToWorkflowOrder(
      const std::string& mission_id, const std::string& order_id) const;

  bool MissionBelongsToStationOrderBatch(
      const std::string& mission_id, const std::string& batch_id) const;

  void CancelWorkflow(
      const std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Response>& response);

  void PauseWorkflow(
      const std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Response>& response);

  void ResumeWorkflow(
      const std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Response>& response);

  void GetWorkflowStatus(
      const std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Response>& response) const;

  void ReprioritizeQueuedMission(
      const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeQueuedMission::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeQueuedMission::Response>& response);

  void ReprioritizeBatch(
      const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Response>& response);

  void PreemptMission(
      const std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Response>& response);

  void EstimateMission(
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Response>& response);

  template <typename ResponseT>
  void RejectSubmitOrder(
      const std::shared_ptr<ResponseT>& response,
      const std::string& message) const;

  template <typename ResponseT>
  void FillSubmitOrderResponse(
      const std::shared_ptr<ResponseT>& response,
      const bool success, const std::string& message, const std::string& mission_id,
      const std::vector<std::string>& mission_ids, const int queue_size) const;

  void SubmitOrder(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Response>& response);

  void SubmitTransportOrder(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitTransportOrder::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitTransportOrder::Response>& response);

  void ListStations(const std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>& response);

  void ListStationRoutes(const std::shared_ptr<robot_interfaces_mission::srv::ListStationRoutes::Response>& response);

  std::optional<robot_tasks::FleetCatalog> LoadFleet(std::string* message) const;

  void ApplyRuntimeFleetState(robot_tasks::FleetCatalog& catalog) const;

  std::string JoinIds(const std::vector<std::string>& ids) const;

  void ListFleetRobots(
      const std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Response>& response);

  void UpdateFleetRobotState(
      const std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Response>& response);

  void UpdateRemoteTaskState(
      const std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Response>& response);

  using RemoteControl = robot_interfaces_fleet::srv::ControlRemoteFleetTask;
  using RemoteControlClient = rclcpp::Client<RemoteControl>;

  struct PendingRemoteControl {
    std::shared_ptr<rmw_request_id_t> header;
    RemoteControlClient::SharedPtr client;
    std::int64_t client_request_id;
    std::chrono::steady_clock::time_point deadline;
    RemoteControl::Response fallback;
  };

  void ForwardRemoteControl(
      const std::shared_ptr<rmw_request_id_t>& header,
      const std::shared_ptr<RemoteControl::Request>& request);

  void ExpireRemoteControlRequests();

  void TruncateFleet(std::optional<robot_tasks::FleetCatalog>& catalog) const;

  void ListRemoteTasks(
      const std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Response>& response)
      const;

  std::optional<robot_tasks::FleetRobotTaskScore> SelectFleetStationTaskCandidate(
      const std::string& required_capability, const std::string& pickup_station,
      const std::string& dropoff_station, std::string* selected_robot_id,
      std::string* message) const;

  void PreviewFleetStationTask(
      const std::shared_ptr<robot_interfaces_fleet::srv::PreviewFleetStationTask::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::PreviewFleetStationTask::Response>& response);

  void SubmitFleetStationTask(
      const std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Request>& request,
      const std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Response>& response);

  void SubmitVda5050Order(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitVda5050Order::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitVda5050Order::Response>& response);

  void SubmitBusinessOrder(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitBusinessOrder::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitBusinessOrder::Response>& response);

  std::optional<robot_tasks::BusinessOrderCatalog> LoadBusinessOrders(
      std::string* message) const;

  void ListBusinessOrderTypes(const std::shared_ptr<robot_interfaces_business::srv::ListBusinessOrderTypes::Response>& response) const;

  void GetOperatorSnapshot(
      const std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Response>& response) const;

  std::optional<robot_tasks::ScenarioCatalog> LoadScenarios(std::string* message) const;

  void ListScenarioTasks(
      const std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Response>& response);

  void SubmitScenarioTask(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioTask::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioTask::Response>& response);

  void ListScenarioWorkflows(
      const std::shared_ptr<robot_interfaces_business::srv::ListScenarioWorkflows::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ListScenarioWorkflows::Response>& response);

  void SubmitScenarioWorkflow(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioWorkflow::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioWorkflow::Response>& response);

  std::optional<robot_tasks::FacilityCatalog> LoadFacilities(std::string* message) const;

  bool ResourceAvailable(const robot_tasks::FacilityResource& resource) const;

  std::string ResourceStatus(const robot_tasks::FacilityResource& resource) const;

  void ListFacilityResources(
      const std::shared_ptr<robot_interfaces_facility::srv::ListFacilityResources::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ListFacilityResources::Response>& response);

  void ReleaseResourcesForHolder(const std::string& holder_id);

  void ReserveFacilityResource(
      const std::shared_ptr<robot_interfaces_facility::srv::ReserveFacilityResource::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ReserveFacilityResource::Response>& response);

  void ReleaseFacilityResource(
      const std::shared_ptr<robot_interfaces_facility::srv::ReleaseFacilityResource::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ReleaseFacilityResource::Response>& response);

  const robot_tasks::FacilityResource* FindFacilityByType(
      const robot_tasks::FacilityCatalog& catalog, const std::string& resource_id,
      const std::string& resource_type, std::string* message) const;

  template <typename ResponseT>
  void FillLiftStateResponse(
      const robot_tasks::FacilityResource& resource,
      const std::shared_ptr<ResponseT>& response) const;

  template <typename ResponseT>
  void FillDoorStateResponse(
      const robot_tasks::FacilityResource& resource,
      const std::shared_ptr<ResponseT>& response) const;

  void RequestLiftSession(
      const std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Response>& response);

  void ReleaseLiftSession(
      const std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Response>& response);

  void GetLiftState(
      const std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Response>& response);

  void GetDoorState(
      const std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Response>& response);

  std::optional<robot_tasks::DockCatalog> LoadDocks(std::string* message) const;

  const robot_tasks::Dock* ResolveDock(
      const robot_tasks::DockCatalog& catalog, const std::string& requested_dock_id,
      std::string* message) const;

  void ListDocks(
      const std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Response>& response);

  void GetDockState(
      const std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Response>& response);

  bool ValidateDockReferences(
      const robot_tasks::Dock& dock, const robot_tasks::FacilityCatalog& facilities,
      const robot_tasks::StationCatalog& stations, std::string* message) const;

  void RequestDocking(
      const std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Response>& response);

  void RequestUndocking(
      const std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Response>& response);

  robot_tasks::PayloadWorkflowState CurrentPayloadWorkflowState() const;

  void ApplyPayloadWorkflowDecision(
      const robot_tasks::PayloadWorkflowDecision& decision);

  void RecordPayloadWorkflowEvent(
      const robot_tasks::PayloadWorkflowDecision& decision);

  void ConfirmLoad(
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Response>& response);

  void ConfirmUnload(
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Response>& response);

  void SetPayloadLoaded(
      const std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Response>& response);

  void ExecuteTopModuleAction(
      const std::shared_ptr<robot_interfaces_facility::srv::ExecuteTopModuleAction::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ExecuteTopModuleAction::Response>& response);

  robot_tasks::MissionLocalizationState CurrentLocalizationState() const;

  void ApplyLocalizationDecision(
      const robot_tasks::MissionLocalizationDecision& decision);

  void HandleLocalizationPose(const geometry_msgs::msg::PoseWithCovarianceStamped& pose);

  void UpdateTrafficEnvelopeFromPose(const geometry_msgs::msg::PoseWithCovarianceStamped& pose);

  void RequestRelocalization(
      const std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Response>& response);

  void SetInitialPoseFromStation(
      const std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Response>& response);

  robot_tasks::MissionSafetyState CurrentMissionSafetyState() const;

  double EffectiveSafetySpeedLimit() const;

  std::string SafetyStateName() const;

  void ApplyMissionSafetyDecision(
      const robot_tasks::MissionSafetyDecision& decision);

  void SetDynamicSpeedLimit(
      const std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Response>& response);

  void ReportObstacleBlockage(
      const std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Response>& response);

  void ClearObstacleBlockage(
      const std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Response>& response);

  void ExecuteFacilityAction(
      const std::shared_ptr<robot_interfaces_facility::srv::ExecuteFacilityAction::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ExecuteFacilityAction::Response>& response);

  void RequestStationConfirmation(
      const std::shared_ptr<robot_interfaces_facility::srv::RequestStationConfirmation::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::RequestStationConfirmation::Response>& response);

  void GetPendingConfirmations(
      const std::shared_ptr<robot_interfaces_facility::srv::GetPendingConfirmations::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::GetPendingConfirmations::Response>& response)
      const;

  void ConfirmStationAction(
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmStationAction::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::ConfirmStationAction::Response>& response);

  void RejectStationAction(
      const std::shared_ptr<robot_interfaces_facility::srv::RejectStationAction::Request>& request,
      const std::shared_ptr<robot_interfaces_facility::srv::RejectStationAction::Response>& response);

  template <typename ResponseT>
  void ResolveStationConfirmation(
      const std::string& confirmation_id, const std::string& state,
      const std::string& operator_id, const std::string& note,
      const std::shared_ptr<ResponseT>& response);

  void ExpireStationConfirmations();

  void ApplyStationConfirmationTimeout(
      const std::string& confirmation_id, StationConfirmation& confirmation);

  void AddStationConfirmation(
      const std::string& confirmation_id, const std::string& station_id,
      const std::string& action, const std::string& mission_id,
      const std::string& operator_hint);

  bool ResolveFulfillmentConfirmation(
      const std::string& confirmation_id, const std::string& state,
      const std::string& operator_id, const std::string& note);

  robot_tasks::StationConfirmationResolveDecision ResolveStationConfirmationForRunner(
      const std::string& confirmation_id, const std::string& state,
      const std::string& operator_id, const std::string& note);

  std::optional<std::vector<std::string>> QueueFulfillmentStationSequence(
      const std::string& fulfillment_id, const std::vector<std::string>& station_ids,
      const int priority, const bool start_if_idle, std::string* message,
      int* queue_size);

  bool FulfillmentExists(const std::string& fulfillment_id) const;

  robot_tasks::FulfillmentSubmitDecision PlanFulfillmentSubmitForRunner(
      const std::string& fulfillment_id, const std::string& order_type,
      const std::size_t station_count, const bool require_two_stations) const;

  template <typename ResponseT>
  bool ApplyFulfillmentSubmitDecision(
      const robot_tasks::FulfillmentSubmitDecision& decision, ResponseT* response) const;

  FulfillmentOrder* FindFulfillment(
      const std::string& fulfillment_id, std::string* message);

  void SubmitPickingWave(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitPickingWave::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitPickingWave::Response>& response);

  void SubmitReplenishmentOrder(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitReplenishmentOrder::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitReplenishmentOrder::Response>& response);

  void SubmitMilkRun(
      const std::shared_ptr<robot_interfaces_business::srv::SubmitMilkRun::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::SubmitMilkRun::Response>& response);

  template <typename ResponseT>
  void SubmitFulfillmentOrder(
      const std::string& fulfillment_id, const std::string& order_type,
      const std::string& sku_id, const std::string& tote_id,
      const std::string& pick_station, const std::string& dropoff_station,
      const int quantity, const int priority, const bool start_if_idle, ResponseT* response);

  void ConfirmPick(
      const std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Response>& response);

  void ConfirmDropoff(
      const std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Response>& response);

  void ReportShortPick(
      const std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Response>& response);

  void GetOrderFulfillmentStatus(
      const std::shared_ptr<robot_interfaces_business::srv::GetOrderFulfillmentStatus::Request>& request,
      const std::shared_ptr<robot_interfaces_business::srv::GetOrderFulfillmentStatus::Response>& response);

  void SubmitStationTransportOrder(
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>& response);

  void SubmitStationOrderBatch(
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationOrderBatch::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationOrderBatch::Response>& response);

  void CancelStationOrderBatch(
      const std::shared_ptr<robot_interfaces_mission::srv::CancelStationOrderBatch::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::CancelStationOrderBatch::Response>& response);

  void EstimateStationTransport(
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationTransport::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationTransport::Response>& response);

  void SubmitStationSequenceTask(
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>& response);

  void EstimateStationSequence(
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationSequence::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationSequence::Response>& response);

  std::vector<std::string> ReservedResourceIds() const;

  const robot_tasks::FacilityResource* SelectChargingResource(
      const robot_tasks::FacilityCatalog& catalog, const std::string& requested_charger_id,
      std::string* message) const;

  void RequestCharging(
      const std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Response>& response);

  void RequestOpportunityCharging(
      const std::shared_ptr<robot_interfaces_mission::srv::RequestOpportunityCharging::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::RequestOpportunityCharging::Response>& response);

  template <typename ResponseT>
  void FillEstimateResponse(
      const robot_tasks::MissionProfile& profile, const double requested_speed_mps,
      const double requested_battery_voltage, ResponseT* response) const;

  template <typename ResponseT>
  void FillStationEstimateResponse(
      const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
      const std::string& pickup_station, const std::string& dropoff_station,
      const double requested_speed_mps, const double requested_battery_voltage,
      ResponseT* response) const;

  template <typename ResponseT>
  void FillStationSequenceEstimateResponse(
      const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
      const std::vector<std::string>& station_ids, const double requested_speed_mps,
      const double requested_battery_voltage, ResponseT* response) const;

  std::optional<double> PreferredPathDistanceOverride(
      const robot_tasks::MissionProfile& profile,
      const std::optional<double> fallback_distance_m) const;

  static std::string BuildNav2PathCacheKey(
      const std::string& frame_id, const std::string& planner_id,
      const robot_tasks::MissionWaypoint& start, const robot_tasks::MissionWaypoint& goal);

  void StoreNav2PathCacheLocked(
      const std::string& key, const double distance_m,
      const std::chrono::steady_clock::time_point now) const;

  std::optional<double> TryComputeNav2PathDistance(
      const robot_tasks::MissionProfile& profile) const;

  double RequestedOrDefaultSpeed(const double requested_speed_mps) const;

  double RequestedOrDefaultBattery(const double requested_battery_voltage) const;

  template <typename ResponseT>
  void FillEstimateFields(
      const robot_tasks::MissionProfile& profile,
      const robot_tasks::MissionPreflightResult& preflight, ResponseT* response,
      const std::string& accepted_message) const;

  robot_tasks::MissionPreflightConfig MakePreflightConfig() const;

  robot_tasks::MissionPreflightConfig MakePreflightConfig(
      const double requested_speed_mps, const double requested_battery_voltage) const;

  robot_tasks::MissionPreflightResult ValidateMissionForQueue(
      const robot_tasks::MissionProfile& profile) const;

  robot_tasks::MissionPreflightResult ValidateStationMissionForQueue(
      const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
      const std::string& pickup_station, const std::string& dropoff_station) const;

  std::optional<robot_tasks::StationCatalog> LoadStations(
      const std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>& response);

  template <typename RequestT, typename ResponseT>
  std::optional<robot_tasks::MissionProfile> CreateStationTransportOrderProfile(
      const RequestT& request,
      const std::shared_ptr<ResponseT>& response);

  template <typename RequestT, typename ResponseT>
  std::optional<robot_tasks::MissionProfile> CreateStationEstimateProfile(
      const RequestT& request,
      const std::shared_ptr<ResponseT>& response);

  template <typename RequestT>
  std::optional<std::vector<robot_tasks::StationSequenceLeg>> BuildStationSequenceProfiles(
      const RequestT& request,
      const robot_tasks::StationCatalog& catalog, std::string* message);

  template <typename RequestT>
  std::optional<robot_tasks::MissionProfile> BuildStationSequenceEstimateProfile(
      const RequestT& request,
      const robot_tasks::StationCatalog& catalog, std::string* message) const;

  template <typename RequestT, typename ResponseT>
  std::optional<robot_tasks::MissionProfile> CreateTransportOrderProfile(
      const RequestT& request,
      const std::shared_ptr<ResponseT>& response);

  bool MissionIdActiveOrQueued(const std::string& mission_id) const;

  std::unordered_set<std::string> ActiveOrQueuedMissionIds() const;

  void SortMissionQueue();

  enum class CancelOutcome { kCommitted, kRejected, kPersistenceFailed };
  struct CancelResult {
    CancelOutcome outcome;
    std::string message;
    explicit operator bool() const { return outcome == CancelOutcome::kCommitted; }
  };
  CancelResult ApplyQueuedMissionStartPolicy(bool start_if_idle, bool preempt_current,
      const std::string& message, std::vector<QueuedMission> queue, std::uint64_t sequence);

  bool CommitMissionQueue(std::vector<QueuedMission> candidate);

  robot_tasks::MissionQueueAdmissionDecision AdmitQueuedMissions(
      const std::vector<QueuedMission>& missions, const bool start_if_idle,
      const bool preempt_current, const std::string& active_cancel_message,
      const std::string& response_message, const bool set_state_when_idle = true);

  robot_tasks::MissionQueueAdmissionDecision AdmitQueuedMission(
      const QueuedMission& mission, const bool start_if_idle, const bool preempt_current,
      const std::string& active_cancel_message, const std::string& response_message,
      const bool set_state_when_idle = true);

  void ApplyMissionQueueAdmissionState(
      const robot_tasks::MissionQueueAdmissionDecision& decision);

  using ReleaseMissionDispatchHold = robot_interfaces_mission::srv::ReleaseMissionDispatchHold;

  void ReleaseDispatchHold(
      const ReleaseMissionDispatchHold::Request& request,
      ReleaseMissionDispatchHold::Response& response);

  bool TakeQueuedMission(
      const robot_tasks::MissionQueueDispatchResult& dispatch,
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void StartNextQueuedMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  std::optional<robot_tasks::MissionProfile> LoadDockProfile(std::string* message) const;

  bool DockAlreadyRequestedOrRunning(const std::string& dock_mission_id) const;

  bool QueueDockMission(const robot_tasks::MissionProfile& dock_profile, const std::string& reason);

  void RequestDockReturn(
      const std::string& reason,
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void HandleChassisState(const robot_interfaces::msg::ChassisState& state);

  bool MatchesActiveStationTransportContext(
      const StationTransportDispatchContext& context) const;

  void ApplyStationTransportPostActions(const bool mission_succeeded);

  void FinishStationTransportTerminal(
      const std::string& mission_id, const std::string& state,
      const std::string& message, const bool mission_succeeded);

  void CompleteStationTransportSuccess(
      const std::string& mission_id, const std::string& message);

  void HandleStationTransportNavigationResult(
      const StationTransportDispatchContext& context, const bool succeeded,
      const bool canceled, const std::string& result_message);

  using StationTransportResultHandler =
      std::function<void(bool succeeded, bool canceled, const std::string& message)>;

  void SendStationTransportGoal(
      const NavigateSequence::Goal& goal,
      const StationTransportDispatchContext& context,
      StationTransportResultHandler on_result = nullptr);

  bool DispatchStationTransportLeg(
      const std::string& mission_id,
      const robot_tasks::StationTransportLeg leg, std::string* message);

  // ---------------------------------------------------------------------------
  // M2 rolling：站点运输按边派发
  //
  // 每一程（到取货站 / 到卸货站）沿站点路径一条边一个 NavigateSequence 目标：
  // 申请到“这条边 + 下一个路口”才发目标；拿不到就进 WAIT_ROUTE 等授予通知；
  // 到达后释放身后的边和上一个路口，再申请下一条边。路权占用者是车辆号 robot_id_。
  // ---------------------------------------------------------------------------

  void EnsureRollingStationKnown();

  // 把被封的路段从目录里摘掉后再找路，用于重新规划。
  std::optional<std::vector<std::string>> FindRouteAvoidingBlocks(
      const robot_tasks::StationCatalog& catalog, const std::string& from,
      const std::string& to) const;

  std::vector<std::string> PlanRollingLegPath(const std::string& target);

  void AdvanceRollingSegment(const StationTransportDispatchContext& context);

  void SendRollingSegmentGoal(
      const StationTransportDispatchContext& context, const std::string& next);

  void OnRollingSegmentResult(
      const StationTransportDispatchContext& context, const std::string& next,
      const bool succeeded, const bool canceled, const std::string& message);

  void OnTrafficGrant(const std::string& event, const robot_tasks::RouteGrant& grant);

  void RetryRollingRoute();

  void ReleaseRobotRouteExceptCurrent();

  void DispatchMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response,
                       const std::string& accepted_message);

  NavigateSequence::Goal BuildMissionGoal(const robot_tasks::MissionProfile& profile);
  void SendMissionGoal(const NavigateSequence::Goal& goal,
                       const std::shared_ptr<std_srvs::srv::Trigger::Response>& response,
                       const std::string& accepted_message);

  bool ApplyMissionResultDecision(
      const robot_tasks::MissionResultWorkflowDecision& result_decision,
      const std::string& completed_mission_id, const bool completed_dock);

  void LogMissionResult(
      const robot_tasks::MissionResultWorkflowDecision& decision, const std::string& mission_id,
      const std::string& facility_id) const;

  void ApplyMissionResultPostActions(
      const robot_tasks::MissionResultWorkflowDecision& result_decision,
      const bool completed_dock,
      const std::optional<robot_tasks::MissionProfile>& dock_profile);

  void PauseMission(
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void ResumeMission(
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void CancelMission(
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void GetMissionRecoveryState(const std::shared_ptr<robot_interfaces_mission::srv::GetMissionRecoveryState::Response>& response) const;

  void ListMissionEvents(
      const std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Request>& request,
      const std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Response>& response) const;

  void ResetMissionRecoveryState(
      const std::shared_ptr<std_srvs::srv::Trigger::Response>& response);

  void MarkResourceOccupiedForMission(const std::string& mission_id);

  void ReleaseResourceForMission(const std::string& mission_id);

  void ReleaseAllResourcesForMission(const std::string& mission_id);

  void CompleteDockingMission(const std::string& mission_id);

  bool HandleDockingContactFailure(const std::string& mission_id);

  void MarkDockingMissionTerminal(
      const std::string& mission_id, const std::string& state, const std::string& message);

  void HandleMissionFailure(const std::string& failure_message, const bool completed_dock);

  CancelResult RequestActiveMissionCancel(const std::string& message,
      std::optional<std::vector<QueuedMission>> queue = std::nullopt,
      std::optional<std::uint64_t> admission_sequence = std::nullopt,
      const std::function<void()>& after_commit = {});
  CancelResult CommitMissionCancellation(std::vector<QueuedMission> queue, bool cancel_active,
      const std::string& message, const std::vector<std::string>& releases);

  using SetSequencePause = robot_interfaces_mission::srv::SetSequencePause;

  bool ManagedResumePending() const;

  const char* ResumeDisplayState() const;

  void ObserveSequencePause(const bool feedback_paused);

  bool UpdateSequencePause(const bool pause, const bool require_persistence = false);

  void ReconcileSequencePause();

  void SendControlRequest(const rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr& client,
                          const std::string& service_name);

  static std::string ToGoalHex(const rclcpp_action::GoalUUID& goal);

  bool PersistRestartState();

  static bool MatchesRemoteReply(
      const RemoteControl::Response& response, const RemoteControl::Response& requested);

  bool SaveConfirmedRemoteReceipt(
      const RemoteControl::Response& response, const RemoteControl::Response& requested);

  void ObserveRecoveredGoal(const action_msgs::msg::GoalStatusArray& current);

  void RecoverNavigationPause();

  void ReportRestartState(std_srvs::srv::Trigger::Response& response) const;

  void Tick();

  void SetState(const std::string& state, const std::string& message, const bool recoverable);

  void RecordMissionEventFor(const std::string& mission_id, const std::string& state,
                             const std::string& previous_state, const std::string& message,
                             const bool recoverable);

  void RecordMissionEvent();

  void PublishState();

  void PublishPayloadState();

  void PublishLocalizationHealth();

  void PublishSafetyState();

  robot_tasks::MissionContext context_;
  std::unique_ptr<robot_tasks::TrafficService> traffic_service_;
  // rolling：任务中枢自己的车当前所在站点（空 = 未知），以及正在执行的那一程。
  std::string rolling_station_id_;
  StationTransportDispatchContext active_rolling_context_;
  rclcpp::TimerBase::SharedPtr rolling_retry_timer_;
  std::string mission_file_;
  std::string dock_mission_file_;
  std::string facility_file_;
  std::string dock_file_;
  std::string fleet_file_;
  int fleet_size_ = 2;
  std::string scenario_file_;
  std::string business_order_file_;
  std::string robot_id_;
  std::string top_module_type_;
  std::string preflight_zones_file_;
  std::string preflight_map_name_;
  std::string action_name_;
  std::string pause_service_name_;
  std::string resume_service_name_;
  std::string cancel_service_name_;
  bool auto_start_queue_ = true;
  bool return_to_dock_after_mission_ = false;
  bool return_to_dock_on_low_battery_ = true;
  bool autostart_ = false;
  bool autostart_sent_ = false;
  bool mission_active_ = false;
  robot_tasks::PauseState paused_;
  std::uint64_t navigation_generation_ = 0;
  std::uint64_t managed_pause_generation_ = 0;
  std::uint64_t managed_pause_revision_ = 0;
  std::uint64_t managed_pause_ack_ = 0;
  bool managed_pause_requested_ = false;
  bool use_legacy_pause_services_ = false;
  bool use_legacy_cancel_service_ = false;
  std::optional<std::int64_t> managed_pause_pending_request_;
  std::chrono::steady_clock::time_point managed_pause_next_retry_;
  bool cancellation_requested_ = false;
  bool queue_running_ = false;
  bool queue_start_requested_ = false;
  bool dispatch_held_ = false;
  bool restart_recovery_required_ = false;
  bool restart_checkpoint_enabled_ = false;
  robot_tasks::MissionRestartStore restart_store_;
  std::string checkpoint_dispatch_id_;
  std::optional<robot_tasks::MissionRestartSnapshot> recovered_state_;
  decltype(robot_tasks::MissionRestartSnapshot::receipts) durable_receipts_;
  std::string recovered_goal_status_ = "NOT_OBSERVED";
  std::optional<rclcpp_action::GoalUUID> recovery_live_goal_;
  bool recovery_pause_ack_ = false;
  std::optional<std::int64_t> recovery_pause_pending_;
  std::chrono::steady_clock::time_point recovery_pause_retry_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr restart_state_srv_;
  rclcpp::Subscription<action_msgs::msg::GoalStatusArray>::SharedPtr recovery_goal_sub_;
  std::uint64_t dispatch_hold_generation_ = 0;
  bool low_battery_dock_request_sent_ = false;
  bool recoverable_ = true;
  bool failure_recovery_enabled_ = true;
  bool preflight_enabled_ = true;
  bool preflight_require_station_route_ = true;
  bool estimate_use_nav2_path_ = true;
  bool opportunity_charge_require_idle_queue_ = true;
  int current_goal_index_ = 0;
  int dock_priority_ = 100;
  int server_timeout_ms_ = 5000;
  int estimate_nav2_server_timeout_ms_ = 50;
  int estimate_nav2_result_timeout_ms_ = 1500;
  int estimate_nav2_total_timeout_ms_ = 1500;
  int estimate_nav2_cache_ttl_ms_ = 5000;
  int estimate_nav2_cache_max_entries_ = 256;
  int failure_retry_limit_ = 1;
  int failure_recovery_priority_ = 90;
  int opportunity_charge_priority_ = 75;
  double dock_low_battery_voltage_ = 22.0;
  double opportunity_charge_threshold_voltage_ = 23.2;
  double critical_charge_threshold_voltage_ = 22.0;
  double estimate_nominal_speed_mps_ = 0.35;
  double estimate_battery_drop_per_meter_ = 0.015;
  double estimate_min_battery_voltage_ = 22.0;
  double preflight_default_speed_limit_mps_ = 0.6;
  double current_battery_voltage_ = 0.0;
  double payload_capacity_kg_ = 30.0;
  double payload_weight_kg_ = 0.0;
  double localization_covariance_threshold_ = 0.5;
  double localization_covariance_xy_ = 0.0;
  double safety_runtime_speed_limit_mps_ = 0.0;
  double safety_zone_speed_limit_mps_ = 0.6;
  std::uint64_t next_queue_sequence_ = 0;
  std::uint64_t next_transport_order_sequence_ = 0;
  std::uint64_t next_station_order_sequence_ = 0;
  std::uint64_t next_station_sequence_order_sequence_ = 0;
  std::uint64_t next_charging_request_sequence_ = 0;
  std::uint64_t next_docking_request_sequence_ = 0;
  std::uint64_t next_fleet_task_sequence_ = 0;
  std::string current_state_ = "INITIALIZING";
  std::string previous_state_ = "UNKNOWN";
  std::string last_message_ = "initializing";
  std::string failure_recovery_policy_ = "retry_then_dock";
  std::string estimate_nav2_compute_path_action_ = "/compute_path_to_pose";
  std::string estimate_nav2_planner_id_;
  std::string active_recovery_mission_id_;
  std::string last_failed_mission_id_;
  std::string last_failure_message_;
  std::string last_recovery_action_;
  std::string pending_workflow_order_id_;
  std::string pending_batch_id_;
  std::string pending_order_id_;
  std::string payload_id_;
  std::string payload_state_ = "EMPTY";
  std::string payload_last_action_ = "none";
  std::string payload_message_ = "payload empty";
  std::string localization_state_ = "UNKNOWN";
  std::string localization_station_id_;
  std::string localization_message_ = "waiting for localization";
  std::string safety_stop_reason_;
  std::string safety_blockage_id_;
  std::string safety_mission_id_;
  std::string safety_message_ = "safety ok";
  int current_failure_retry_count_ = 0;
  bool payload_loaded_ = false;
  bool localization_localized_ = false;
  bool localization_pause_on_lost_ = true;
  bool localization_paused_mission_ = false;
  bool safety_obstacle_blocked_ = false;
  bool safety_obstacle_pause_on_blockage_ = true;
  bool safety_blockage_paused_mission_ = false;
  std::optional<robot_tasks::MissionProfile> profile_;
  std::vector<QueuedMission> mission_queue_;
  std::unordered_map<std::string, StationTransportExecutionRecord>
      station_transport_executions_;
  std::string active_station_transport_id_;
  std::vector<robot_tasks::MissionEvent> mission_events_;
  std::unordered_set<std::string> paused_workflow_orders_;
  std::unordered_map<std::string, robot_tasks::RuntimeFleetRobotState> runtime_fleet_state_;
  std::uint64_t remote_control_relay_id_ = 0;
  std::unordered_map<std::string, RemoteControlClient::SharedPtr> remote_control_clients_;
  std::unordered_map<std::uint64_t, PendingRemoteControl> remote_control_pending_;
  rclcpp::Service<RemoteControl>::SharedPtr remote_control_srv_;
  std::unordered_map<std::string, RemoteTaskState> remote_tasks_;
  robot_tasks::FacilityReservationMap facility_reservations_;
  robot_tasks::MissionResourceMap facility_resource_by_mission_;
  std::unordered_map<std::string, StationConfirmation> station_confirmations_;
  std::unordered_map<std::string, FulfillmentOrder> fulfillment_orders_;
  robot_tasks::DockingStateMap dock_states_;
  robot_tasks::DockingMissionMap dock_by_mission_;
  GoalHandleNavigateSequence::SharedPtr current_goal_handle_;
  rclcpp_action::Client<NavigateSequence>::SharedPtr action_client_;
  rclcpp::Node::SharedPtr nav2_path_node_;
  rclcpp_action::Client<ComputePathToPose>::SharedPtr nav2_path_client_;
  struct Nav2PathCacheEntry {
    double distance_m = 0.0;
    std::chrono::steady_clock::time_point expires_at;
  };
  mutable std::mutex nav2_path_mutex_;
  mutable std::unordered_map<std::string, Nav2PathCacheEntry> nav2_path_cache_;
  rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr pause_client_;
  rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr resume_client_;
  rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr cancel_client_;
  rclcpp::Client<SetSequencePause>::SharedPtr sequence_pause_client_;
  rclcpp::Publisher<robot_interfaces::msg::RobotState>::SharedPtr state_pub_;
  rclcpp::Publisher<robot_interfaces::msg::PayloadState>::SharedPtr payload_state_pub_;
  rclcpp::Publisher<robot_interfaces::msg::LocalizationHealth>::SharedPtr
      localization_health_pub_;
  rclcpp::Publisher<robot_interfaces::msg::SafetyState>::SharedPtr safety_state_pub_;
  rclcpp::Publisher<geometry_msgs::msg::PoseWithCovarianceStamped>::SharedPtr initial_pose_pub_;
  rclcpp::Subscription<robot_interfaces::msg::ChassisState>::SharedPtr chassis_sub_;
  rclcpp::Subscription<geometry_msgs::msg::PoseWithCovarianceStamped>::SharedPtr amcl_pose_sub_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr start_srv_;
  rclcpp::Service<ReleaseMissionDispatchHold>::SharedPtr dispatch_hold_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr reload_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr pause_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr resume_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr cancel_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::GetMissionRecoveryState>::SharedPtr
      v2_recovery_state_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ListMissionEvents>::SharedPtr
      v2_list_mission_events_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr reset_recovery_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::EnqueueMission>::SharedPtr v2_enqueue_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::CancelQueuedMission>::SharedPtr
      v2_cancel_queued_srv_;
  rclcpp::Service<robot_interfaces_business::srv::CancelWorkflow>::SharedPtr
      v2_cancel_workflow_srv_;
  rclcpp::Service<robot_interfaces_business::srv::PauseWorkflow>::SharedPtr
      v2_pause_workflow_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ResumeWorkflow>::SharedPtr
      v2_resume_workflow_srv_;
  rclcpp::Service<robot_interfaces_business::srv::GetWorkflowStatus>::SharedPtr
      v2_get_workflow_status_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ReprioritizeQueuedMission>::SharedPtr
      v2_reprioritize_queued_mission_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ReprioritizeBatch>::SharedPtr
      v2_reprioritize_batch_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::PreemptMission>::SharedPtr v2_preempt_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::EstimateMissionCost>::SharedPtr
      v2_estimate_mission_srv_;
  rclcpp::Service<robot_interfaces_business::srv::SubmitOrder>::SharedPtr
      v2_submit_unified_order_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ListStations>::SharedPtr v2_list_stations_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ListStationRoutes>::SharedPtr
      v2_list_station_routes_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::ListFleetRobots>::SharedPtr
      v2_list_fleet_robots_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::UpdateFleetRobotState>::SharedPtr
      v2_update_fleet_robot_state_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::ListRemoteTasks>::SharedPtr
      v2_list_remote_tasks_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::UpdateRemoteTaskState>::SharedPtr
      v2_update_remote_task_state_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::PreviewFleetStationTask>::SharedPtr
      v2_preview_fleet_station_task_srv_;
  rclcpp::Service<robot_interfaces_fleet::srv::SubmitFleetStationTask>::SharedPtr
      v2_submit_fleet_station_task_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ListBusinessOrderTypes>::SharedPtr
      v2_list_business_order_types_srv_;
  rclcpp::Service<robot_interfaces_business::srv::GetOperatorSnapshot>::SharedPtr
      v2_get_operator_snapshot_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ListScenarioTasks>::SharedPtr
      v2_list_scenario_tasks_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ListScenarioWorkflows>::SharedPtr
      v2_list_scenario_workflows_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ListFacilityResources>::SharedPtr
      v2_list_facility_resources_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ReserveFacilityResource>::SharedPtr
      v2_reserve_facility_resource_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ReleaseFacilityResource>::SharedPtr
      v2_release_facility_resource_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::RequestLiftSession>::SharedPtr
      v2_request_lift_session_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ReleaseLiftSession>::SharedPtr
      v2_release_lift_session_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::GetLiftState>::SharedPtr
      v2_get_lift_state_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::GetDoorState>::SharedPtr
      v2_get_door_state_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::ListDocks>::SharedPtr v2_list_docks_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::RequestDocking>::SharedPtr
      v2_request_docking_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::RequestUndocking>::SharedPtr
      v2_request_undocking_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::GetDockState>::SharedPtr
      v2_get_dock_state_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ConfirmLoad>::SharedPtr
      v2_confirm_load_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ConfirmUnload>::SharedPtr
      v2_confirm_unload_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::SetPayloadLoaded>::SharedPtr
      v2_set_payload_loaded_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ExecuteTopModuleAction>::SharedPtr
      v2_execute_top_module_action_srv_;
  rclcpp::Service<robot_interfaces_navigation::srv::RequestRelocalization>::SharedPtr
      v2_request_relocalization_srv_;
  rclcpp::Service<robot_interfaces_navigation::srv::SetInitialPoseFromStation>::SharedPtr
      v2_set_initial_pose_from_station_srv_;
  rclcpp::Service<robot_interfaces_navigation::srv::SetDynamicSpeedLimit>::SharedPtr
      v2_set_dynamic_speed_limit_srv_;
  rclcpp::Service<robot_interfaces_navigation::srv::ReportObstacleBlockage>::SharedPtr
      v2_report_obstacle_blockage_srv_;
  rclcpp::Service<robot_interfaces_navigation::srv::ClearObstacleBlockage>::SharedPtr
      v2_clear_obstacle_blockage_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::RequestCharging>::SharedPtr
      v2_request_charging_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::RequestOpportunityCharging>::SharedPtr
      v2_request_opportunity_charging_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ExecuteFacilityAction>::SharedPtr
      v2_execute_facility_action_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::RequestStationConfirmation>::SharedPtr
      v2_request_station_confirmation_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::GetPendingConfirmations>::SharedPtr
      v2_get_pending_confirmations_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::ConfirmStationAction>::SharedPtr
      v2_confirm_station_action_srv_;
  rclcpp::Service<robot_interfaces_facility::srv::RejectStationAction>::SharedPtr
      v2_reject_station_action_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ConfirmPick>::SharedPtr v2_confirm_pick_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ConfirmDropoff>::SharedPtr
      v2_confirm_dropoff_srv_;
  rclcpp::Service<robot_interfaces_business::srv::ReportShortPick>::SharedPtr
      v2_report_short_pick_srv_;
  rclcpp::Service<robot_interfaces_business::srv::GetOrderFulfillmentStatus>::SharedPtr
      v2_get_order_fulfillment_status_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::SubmitStationTransportOrder>::SharedPtr
      v2_submit_station_order_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::SubmitStationOrderBatch>::SharedPtr
      v2_submit_station_order_batch_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::CancelStationOrderBatch>::SharedPtr
      v2_cancel_station_order_batch_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::SubmitStationSequenceTask>::SharedPtr
      v2_submit_station_sequence_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::EstimateStationTransport>::SharedPtr
      v2_estimate_station_transport_srv_;
  rclcpp::Service<robot_interfaces_mission::srv::EstimateStationSequence>::SharedPtr
      v2_estimate_station_sequence_srv_;
  struct HealthDispatchLatchState {
    bool has_received = false;
    bool latched = false;
    bool expired = false;
    std::uint64_t active_generation = 0;
    std::uint64_t last_msg_seq = 0;
    std::int64_t valid_until_mono_ns = 0;
    bool stop_new_dispatch = false;
    std::uint32_t consecutive_recover_windows = 0;
    std::int64_t last_recover_runq_sample_ns = 0;
    std::int64_t last_recover_net_sample_ns = 0;

    void CheckExpiry(const std::int64_t now_mono_ns) {
      if (has_received && now_mono_ns > valid_until_mono_ns) {
        expired = true;
        latched = true;
        stop_new_dispatch = true;
        consecutive_recover_windows = 0;
        last_recover_runq_sample_ns = 0;
        last_recover_net_sample_ns = 0;
      }
    }

    void OnMessage(const robot_interfaces_navigation::msg::HealthSpeedCap& msg,
                   const std::int64_t now_mono_ns, const std::uint32_t recover_windows_required) {
      if (msg.monitor_generation == 0U) {
        return;
      }
      if (has_received) {
        if (msg.monitor_generation < active_generation) {
          return;
        }
        if (msg.monitor_generation == active_generation && msg.msg_seq <= last_msg_seq) {
          return;
        }
      }
      CheckExpiry(now_mono_ns);
      const bool gen_changed = !has_received || msg.monitor_generation > active_generation;
      has_received = true;
      active_generation = msg.monitor_generation;
      last_msg_seq = msg.msg_seq;
      valid_until_mono_ns = msg.valid_until_mono_ns;
      if (gen_changed) {
        consecutive_recover_windows = 0;
        last_recover_runq_sample_ns = 0;
        last_recover_net_sample_ns = 0;
      }
      const bool degraded = !msg.healthy || msg.telemetry_stale || msg.stop_new_dispatch;
      if (degraded) {
        latched = true;
        stop_new_dispatch = stop_new_dispatch || msg.stop_new_dispatch;
        consecutive_recover_windows = 0;
        last_recover_runq_sample_ns = 0;
        last_recover_net_sample_ns = 0;
      }
      if (now_mono_ns > msg.valid_until_mono_ns) {
        expired = true;
        latched = true;
        stop_new_dispatch = true;
        consecutive_recover_windows = 0;
        last_recover_runq_sample_ns = 0;
        last_recover_net_sample_ns = 0;
        return;
      }
      expired = false;
      if (!degraded && latched) {
        const bool all_advanced =
            msg.runq_sample_mono_ns > 0 && msg.net_sample_mono_ns > 0 &&
            msg.runq_sample_mono_ns > last_recover_runq_sample_ns &&
            msg.net_sample_mono_ns > last_recover_net_sample_ns;
        if (all_advanced) {
          last_recover_runq_sample_ns = msg.runq_sample_mono_ns;
          last_recover_net_sample_ns = msg.net_sample_mono_ns;
          ++consecutive_recover_windows;
          if (consecutive_recover_windows >= std::max<std::uint32_t>(1U, recover_windows_required)) {
            latched = false;
            stop_new_dispatch = false;
            consecutive_recover_windows = 0;
          }
        }
      }
    }
  };

  static std::int64_t SteadyMonoNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
  }

  bool HealthDispatchBlocked() {
    health_dispatch_latch_.CheckExpiry(SteadyMonoNs());
    return health_dispatch_latch_.stop_new_dispatch;
  }

  std::unique_ptr<robot_tasks::ActionLifecycleManager> action_lifecycle_;
  std::unique_ptr<robot_tasks::MotionEpochSyncClient> motion_epoch_sync_;
  std::uint64_t motion_epoch_ = 0U;
  double traffic_footprint_half_length_m_ = 0.30;
  double traffic_footprint_half_width_m_ = 0.25;
  double traffic_footprint_rear_overhang_m_ = 0.10;
  double traffic_footprint_inflation_m_ = 0.05;
  std::uint32_t health_recover_windows_ = 5U;
  HealthDispatchLatchState health_dispatch_latch_;
  rclcpp::Subscription<robot_interfaces_navigation::msg::HealthSpeedCap>::SharedPtr
      health_speed_cap_sub_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr return_to_dock_srv_;
  rclcpp::TimerBase::SharedPtr timer_;
};
