#include "mission_runner_node.hpp"

using namespace std::chrono_literals;
using robot_tasks::SanitizeId;

robot_tasks::MissionActionResultCode MissionRunnerNode::ToMissionActionResultCode(
    const GoalHandleNavigateSequence::WrappedResult& result) {
  if (IsCancelledResult(result)) {
    return robot_tasks::MissionActionResultCode::kCanceled;
  }
  return result.code == rclcpp_action::ResultCode::SUCCEEDED
             ? robot_tasks::MissionActionResultCode::kSucceeded
             : robot_tasks::MissionActionResultCode::kFailed;
}

bool MissionRunnerNode::IsCancelledResult(const GoalHandleNavigateSequence::WrappedResult& result) {
  return robot_tasks::IsSequenceCancelled(
      result.code == rclcpp_action::ResultCode::CANCELED,
      result.code == rclcpp_action::ResultCode::ABORTED,
      result.result ? result.result->message : "");
}

geometry_msgs::msg::PoseStamped MissionRunnerNode::PoseStampedFromWaypoint(
    const robot_tasks::MissionWaypoint& waypoint, const std::string& frame_id,
    const rclcpp::Time& stamp) {
  geometry_msgs::msg::PoseStamped pose;
  pose.header.stamp = stamp;
  pose.header.frame_id = frame_id.empty() ? "map" : frame_id;
  pose.pose.position.x = waypoint.x;
  pose.pose.position.y = waypoint.y;
  pose.pose.orientation = QuaternionFromYaw(waypoint.yaw);
  return pose;
}

geometry_msgs::msg::Quaternion MissionRunnerNode::QuaternionFromYaw(const double yaw) {
  geometry_msgs::msg::Quaternion q;
  q.z = std::sin(yaw * 0.5);
  q.w = std::cos(yaw * 0.5);
  return q;
}

MissionRunnerNode::MissionRunnerNode() : Node("mission_runner_node") {
  const auto default_mission_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "missions" / "demo_patrol.yaml";
  const auto default_dock_mission_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "missions" / "dock_return.yaml";
  const auto default_station_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "stations" / "warehouse_stations.yaml";
  const auto default_facility_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "facilities" / "warehouse_facilities.yaml";
  const auto default_dock_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "docks" / "docks.yaml";
  const auto default_fleet_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "fleet" / "warehouse_fleet.yaml";
  const auto default_scenario_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "scenarios" / "industry_scenarios.yaml";
  const auto default_business_order_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_tasks")) /
      "config" / "business_orders" / "business_orders.yaml";
  const auto default_zones_file =
      std::filesystem::path(ament_index_cpp::get_package_share_directory("robot_navigation")) /
      "config" / "map_zones.yaml";
  mission_file_ = declare_parameter<std::string>("mission_file", default_mission_file.string());
  dock_mission_file_ =
      declare_parameter<std::string>("dock_mission_file", default_dock_mission_file.string());
  context_.station_file = declare_parameter<std::string>("station_file", default_station_file.string());
  facility_file_ =
      declare_parameter<std::string>("facility_file", default_facility_file.string());
  dock_file_ = declare_parameter<std::string>("dock_file", default_dock_file.string());
  fleet_file_ = declare_parameter<std::string>("fleet_file", default_fleet_file.string());
  // M2：车队文件里有 6 台，只加载前 fleet_size 台（<=0 表示全部）。默认 2 与旧行为一致。
  fleet_size_ = declare_parameter<int>("fleet_size", 2);
  scenario_file_ =
      declare_parameter<std::string>("scenario_file", default_scenario_file.string());
  business_order_file_ = declare_parameter<std::string>(
      "business_order_file", default_business_order_file.string());
  robot_id_ = declare_parameter<std::string>("robot_id", "robot_1");
  preflight_zones_file_ =
      declare_parameter<std::string>("preflight_zones_file", default_zones_file.string());
  preflight_map_name_ = declare_parameter<std::string>("preflight_map_name", "indoor_room");
  action_name_ = declare_parameter<std::string>("action_name", "/navigate_sequence");
  pause_service_name_ = declare_parameter<std::string>("pause_service_name", "/pause_mission");
  resume_service_name_ = declare_parameter<std::string>("resume_service_name", "/resume_mission");
  cancel_service_name_ = declare_parameter<std::string>("cancel_service_name", "/cancel_mission");
  auto_start_queue_ = declare_parameter<bool>("auto_start_queue", true);
  return_to_dock_after_mission_ = declare_parameter<bool>("return_to_dock_after_mission", false);
  return_to_dock_on_low_battery_ = declare_parameter<bool>("return_to_dock_on_low_battery", true);
  autostart_ = declare_parameter<bool>("autostart", false);
  const auto checkpoint_path = declare_parameter<std::string>("restart_checkpoint_path", "");
  restart_checkpoint_enabled_ = !checkpoint_path.empty();
  if (restart_checkpoint_enabled_) {
    using Start = robot_tasks::MissionRestartStore::Start;
    const auto opened = restart_store_.Open(checkpoint_path);
    restart_recovery_required_ = opened != Start::kFresh;
    if (opened == Start::kExisting) {
      auto saved = restart_store_.Read();
      if (saved && saved->robot_id == robot_id_) {
        recovered_state_ = std::move(saved);
        remote_tasks_ = recovered_state_->remote_tasks;
        const auto sequences = mission_runner_detail::RecoveredSequences(*recovered_state_);
        next_fleet_task_sequence_ = sequences.fleet;
        next_queue_sequence_ = sequences.queue;
      }
    }
    if (restart_recovery_required_) {
      RCLCPP_WARN(get_logger(), "dispatch inhibited pending restart reconciliation: %s",
                  checkpoint_path.c_str());
    }
  }
  dock_priority_ = declare_parameter<int>("dock_priority", 100);
  server_timeout_ms_ = declare_parameter<int>("server_timeout_ms", 5000);
  dock_low_battery_voltage_ = declare_parameter<double>("dock_low_battery_voltage", 22.0);
  opportunity_charge_threshold_voltage_ =
      declare_parameter<double>("opportunity_charge_threshold_voltage", 23.2);
  critical_charge_threshold_voltage_ =
      declare_parameter<double>("critical_charge_threshold_voltage", dock_low_battery_voltage_);
  opportunity_charge_priority_ = declare_parameter<int>("opportunity_charge_priority", 75);
  opportunity_charge_require_idle_queue_ =
      declare_parameter<bool>("opportunity_charge_require_idle_queue", true);
  estimate_nominal_speed_mps_ = declare_parameter<double>("estimate_nominal_speed_mps", 0.35);
  estimate_battery_drop_per_meter_ =
      declare_parameter<double>("estimate_battery_drop_per_meter", 0.015);
  estimate_min_battery_voltage_ =
      declare_parameter<double>("estimate_min_battery_voltage", dock_low_battery_voltage_);
  estimate_use_nav2_path_ = declare_parameter<bool>("estimate_use_nav2_path", true);
  estimate_nav2_compute_path_action_ =
      declare_parameter<std::string>("estimate_nav2_compute_path_action", "/compute_path_to_pose");
  estimate_nav2_planner_id_ = declare_parameter<std::string>("estimate_nav2_planner_id", "");
  estimate_nav2_server_timeout_ms_ =
      declare_parameter<int>("estimate_nav2_server_timeout_ms", 50);
  estimate_nav2_result_timeout_ms_ =
      declare_parameter<int>("estimate_nav2_result_timeout_ms", 1500);
  estimate_nav2_total_timeout_ms_ =
      declare_parameter<int>("estimate_nav2_total_timeout_ms", 1500);
  estimate_nav2_cache_ttl_ms_ =
      declare_parameter<int>("estimate_nav2_cache_ttl_ms", 5000);
  estimate_nav2_cache_max_entries_ =
      declare_parameter<int>("estimate_nav2_cache_max_entries", 256);
  failure_recovery_enabled_ = declare_parameter<bool>("failure_recovery_enabled", true);
  failure_recovery_policy_ =
      declare_parameter<std::string>("failure_recovery_policy", "retry_then_dock");
  failure_retry_limit_ = declare_parameter<int>("failure_retry_limit", 1);
  failure_recovery_priority_ = declare_parameter<int>("failure_recovery_priority", 90);
  preflight_enabled_ = declare_parameter<bool>("preflight_enabled", true);
  preflight_require_station_route_ =
      declare_parameter<bool>("preflight_require_station_route", true);
  preflight_default_speed_limit_mps_ =
      declare_parameter<double>("preflight_default_speed_limit_mps", 0.6);
  context_.traffic_intersection_locks_enabled =
      declare_parameter<bool>("traffic_intersection_locks_enabled", true);
  // M2：rolling = 边走边申请前方路段、拿不到排队（默认）；whole_route = 入队时锁整条
  // 路径、拿不到拒绝（旧行为，对照组）。
  context_.traffic_reservation_mode =
      declare_parameter<std::string>("traffic_reservation_mode", "rolling");
  if (context_.traffic_reservation_mode != "rolling" &&
      context_.traffic_reservation_mode != "whole_route") {
    RCLCPP_WARN(
        get_logger(), "unknown traffic_reservation_mode '%s', using rolling",
        context_.traffic_reservation_mode.c_str());
    context_.traffic_reservation_mode = "rolling";
  }
  payload_capacity_kg_ = declare_parameter<double>("payload_capacity_kg", 30.0);
  top_module_type_ = declare_parameter<std::string>("top_module_type", "manual_load");
  localization_covariance_threshold_ =
      declare_parameter<double>("localization_covariance_threshold", 0.5);
  localization_pause_on_lost_ = declare_parameter<bool>("localization_pause_on_lost", true);
  safety_zone_speed_limit_mps_ =
      declare_parameter<double>("safety_zone_speed_limit_mps", preflight_default_speed_limit_mps_);
  safety_obstacle_pause_on_blockage_ =
      declare_parameter<bool>("safety_obstacle_pause_on_blockage", true);
  traffic_footprint_half_length_m_ =
      declare_parameter<double>("traffic_footprint_half_length_m", 0.30);
  traffic_footprint_half_width_m_ =
      declare_parameter<double>("traffic_footprint_half_width_m", 0.25);
  traffic_footprint_rear_overhang_m_ =
      declare_parameter<double>("traffic_footprint_rear_overhang_m", 0.10);
  traffic_footprint_inflation_m_ =
      declare_parameter<double>("traffic_footprint_inflation_m", 0.05);

  action_client_ = rclcpp_action::create_client<NavigateSequence>(this, action_name_);
  motion_epoch_sync_ = std::make_unique<robot_tasks::MotionEpochSyncClient>(this);
  action_lifecycle_ = std::make_unique<robot_tasks::ActionLifecycleManager>(
      [this](const std::string& slot, const std::uint64_t token,
             const std::shared_ptr<void>& handle) {
        auto typed = std::static_pointer_cast<GoalHandleNavigateSequence>(handle);
        if (typed && action_client_) {
          action_client_->async_cancel_goal(
              typed,
              [this, slot, token](
                  const rclcpp_action::Client<NavigateSequence>::CancelResponse::SharedPtr resp) {
                using CancelGoalResp = action_msgs::srv::CancelGoal::Response;
                robot_tasks::ActionLifecycleManager::CancelReply reply =
                    robot_tasks::ActionLifecycleManager::CancelReply::kUnresolved;
                if (resp) {
                  if (resp->return_code == CancelGoalResp::ERROR_NONE ||
                      resp->return_code == CancelGoalResp::ERROR_GOAL_TERMINATED) {
                    reply = robot_tasks::ActionLifecycleManager::CancelReply::kAccepted;
                  } else {
                    reply = robot_tasks::ActionLifecycleManager::CancelReply::kRejected;
                  }
                }
                const bool applied =
                    action_lifecycle_ && action_lifecycle_->OnCancelReply(slot, token, reply);
                if (applied &&
                    reply != robot_tasks::ActionLifecycleManager::CancelReply::kAccepted &&
                    motion_epoch_sync_) {
                  motion_epoch_sync_->Seal(true);
                }
              });
        }
      },
      [this](const std::string&, const std::uint64_t) {
        ++motion_epoch_;
        if (motion_epoch_sync_) {
          motion_epoch_sync_->Seal(true);
        }
      });
  health_recover_windows_ = static_cast<std::uint32_t>(
      std::max<int>(1, declare_parameter<int>("health_recover_windows", 5)));
  health_speed_cap_sub_ =
      create_subscription<robot_interfaces_navigation::msg::HealthSpeedCap>(
          "/system_health/speed_cap", rclcpp::QoS(10).reliable().transient_local(),
          [this](robot_interfaces_navigation::msg::HealthSpeedCap::SharedPtr msg) {
            health_dispatch_latch_.OnMessage(*msg, SteadyMonoNs(), health_recover_windows_);
          });
  nav2_path_node_ = std::make_shared<rclcpp::Node>(
      "mission_runner_nav2_path_estimator",
      rclcpp::NodeOptions().use_global_arguments(false));
  nav2_path_client_ =
      rclcpp_action::create_client<ComputePathToPose>(
          nav2_path_node_, estimate_nav2_compute_path_action_);
  pause_client_ = create_client<std_srvs::srv::Trigger>(pause_service_name_);
  resume_client_ = create_client<std_srvs::srv::Trigger>(resume_service_name_);
  cancel_client_ = create_client<std_srvs::srv::Trigger>(cancel_service_name_);
  sequence_pause_client_ = create_client<SetSequencePause>("/v2/set_sequence_pause");
  use_legacy_pause_services_ =
      pause_service_name_ != "/pause_mission" || resume_service_name_ != "/resume_mission";
  use_legacy_cancel_service_ = cancel_service_name_ != "/cancel_mission";
  state_pub_ = create_publisher<robot_interfaces::msg::RobotState>("/mission_runner/state", 10);
  payload_state_pub_ =
      create_publisher<robot_interfaces::msg::PayloadState>("/payload/state", 10);
  localization_health_pub_ =
      create_publisher<robot_interfaces::msg::LocalizationHealth>("/localization_health", 10);
  safety_state_pub_ =
      create_publisher<robot_interfaces::msg::SafetyState>("/safety_state", 10);
  initial_pose_pub_ =
      create_publisher<geometry_msgs::msg::PoseWithCovarianceStamped>("/initialpose", 10);
  chassis_sub_ = create_subscription<robot_interfaces::msg::ChassisState>(
      "/chassis/state", 10,
      [this](robot_interfaces::msg::ChassisState::SharedPtr msg) { HandleChassisState(*msg); });
  amcl_pose_sub_ = create_subscription<geometry_msgs::msg::PoseWithCovarianceStamped>(
      "/amcl_pose", 10,
      [this](geometry_msgs::msg::PoseWithCovarianceStamped::SharedPtr msg) {
        HandleLocalizationPose(*msg);
        UpdateTrafficEnvelopeFromPose(*msg);
      });
  if (restart_checkpoint_enabled_) {
    restart_state_srv_ = create_service<std_srvs::srv::Trigger>(
        "/v2/get_mission_restart_state",
        [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
               std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
          ReportRestartState(*response);
        });
  }
  if (recovered_state_ && !recovered_state_->goal_uuid.empty()) {
    recovery_goal_sub_ = create_subscription<action_msgs::msg::GoalStatusArray>(
        action_name_ + "/_action/status", rclcpp::QoS(1).reliable().transient_local(),
        [this](action_msgs::msg::GoalStatusArray::ConstSharedPtr status) {
          ObserveRecoveredGoal(*status);
        });
  }
  start_srv_ = create_service<std_srvs::srv::Trigger>(
      "/start_mission_profile",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        StartMission(response);
      });
  reload_srv_ = create_service<std_srvs::srv::Trigger>(
      "/reload_mission_profile",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        LoadProfile(response);
      });
  pause_srv_ = create_service<std_srvs::srv::Trigger>(
      "/pause_mission_profile",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        PauseMission(response);
      });
  resume_srv_ = create_service<std_srvs::srv::Trigger>(
      "/resume_mission_profile",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        ResumeMission(response);
      });
  cancel_srv_ = create_service<std_srvs::srv::Trigger>(
      "/cancel_mission_profile",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        CancelMission(response);
      });
  dispatch_hold_srv_ = create_service<ReleaseMissionDispatchHold>(
      "/v2/release_mission_dispatch_hold",
      [this](const std::shared_ptr<ReleaseMissionDispatchHold::Request> request,
             std::shared_ptr<ReleaseMissionDispatchHold::Response> response) {
        ReleaseDispatchHold(*request, *response);
      });
  v2_recovery_state_srv_ =
      create_service<robot_interfaces_mission::srv::GetMissionRecoveryState>(
          "/v2/get_mission_recovery_state",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::GetMissionRecoveryState::Request>,
              std::shared_ptr<
                  robot_interfaces_mission::srv::GetMissionRecoveryState::Response>
                  response) { GetMissionRecoveryState(response); });
  v2_list_mission_events_srv_ =
      create_service<robot_interfaces_mission::srv::ListMissionEvents>(
          "/v2/list_mission_events",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Response>
                  response) { ListMissionEvents(request, response); });
  reset_recovery_srv_ = create_service<std_srvs::srv::Trigger>(
      "/reset_mission_recovery_state",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        ResetMissionRecoveryState(response);
      });
  v2_enqueue_srv_ = create_service<robot_interfaces_mission::srv::EnqueueMission>(
      "/v2/enqueue_mission_profile",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Request>
                 request,
             std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Response>
                 response) { EnqueueMission(request, response); });
  v2_cancel_queued_srv_ =
      create_service<robot_interfaces_mission::srv::CancelQueuedMission>(
          "/v2/cancel_queued_mission",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Response>
                  response) { CancelQueuedMission(request, response); });
  v2_cancel_workflow_srv_ = create_service<robot_interfaces_business::srv::CancelWorkflow>(
      "/v2/cancel_workflow",
      [this](const std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Request>
                 request,
             std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Response>
                 response) { CancelWorkflow(request, response); });
  v2_pause_workflow_srv_ = create_service<robot_interfaces_business::srv::PauseWorkflow>(
      "/v2/pause_workflow",
      [this](const std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Request>
                 request,
             std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Response>
                 response) { PauseWorkflow(request, response); });
  v2_resume_workflow_srv_ = create_service<robot_interfaces_business::srv::ResumeWorkflow>(
      "/v2/resume_workflow",
      [this](const std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Request>
                 request,
             std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Response>
                 response) { ResumeWorkflow(request, response); });
  v2_get_workflow_status_srv_ =
      create_service<robot_interfaces_business::srv::GetWorkflowStatus>(
          "/v2/get_workflow_status",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Response>
                  response) { GetWorkflowStatus(request, response); });
  v2_reprioritize_queued_mission_srv_ =
      create_service<robot_interfaces_mission::srv::ReprioritizeQueuedMission>(
          "/v2/reprioritize_queued_mission",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::ReprioritizeQueuedMission::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_mission::srv::ReprioritizeQueuedMission::Response>
                  response) { ReprioritizeQueuedMission(request, response); });
  v2_reprioritize_batch_srv_ =
      create_service<robot_interfaces_mission::srv::ReprioritizeBatch>(
          "/v2/reprioritize_batch",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Response>
                  response) { ReprioritizeBatch(request, response); });
  v2_preempt_srv_ = create_service<robot_interfaces_mission::srv::PreemptMission>(
      "/v2/preempt_mission_profile",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Request>
                 request,
             std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Response>
                 response) { PreemptMission(request, response); });
  v2_estimate_mission_srv_ =
      create_service<robot_interfaces_mission::srv::EstimateMissionCost>(
          "/v2/estimate_mission_cost",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Response>
                  response) { EstimateMission(request, response); });
  v2_submit_unified_order_srv_ =
      create_service<robot_interfaces_business::srv::SubmitOrder>(
          "/v2/submit_order",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Response>
                  response) { SubmitOrder(request, response); });
  v2_list_stations_srv_ = create_service<robot_interfaces_mission::srv::ListStations>(
      "/v2/list_stations",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::ListStations::Request>,
             std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>
                 response) { ListStations(response); });
  v2_list_station_routes_srv_ =
      create_service<robot_interfaces_mission::srv::ListStationRoutes>(
          "/v2/list_station_routes",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::ListStationRoutes::Request>,
              std::shared_ptr<robot_interfaces_mission::srv::ListStationRoutes::Response>
                  response) { ListStationRoutes(response); });
  traffic_service_ =
      std::make_unique<robot_tasks::TrafficService>(this, context_, restart_recovery_required_);
  traffic_service_->SetGrantCallback(
      [this](const std::string& event, const robot_tasks::RouteGrant& grant) {
        OnTrafficGrant(event, grant);
      });
  // rolling：被封路挡住时每秒重试一次（排队的申请由授予通知唤醒，这里也顺带重申请兜底）。
  rolling_retry_timer_ = create_wall_timer(
      std::chrono::seconds(1), [this]() { RetryRollingRoute(); });
  RCLCPP_INFO(
      get_logger(), "traffic_reservation_mode=%s",
      context_.traffic_reservation_mode.c_str());
  v2_list_fleet_robots_srv_ =
      create_service<robot_interfaces_fleet::srv::ListFleetRobots>(
          "/v2/list_fleet_robots",
          [this](
              const std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Response>
                  response) { ListFleetRobots(request, response); });
  v2_update_fleet_robot_state_srv_ =
      create_service<robot_interfaces_fleet::srv::UpdateFleetRobotState>(
          "/v2/update_fleet_robot_state",
          [this](
              const std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Response>
                  response) { UpdateFleetRobotState(request, response); });
  v2_update_remote_task_state_srv_ =
      create_service<robot_interfaces_fleet::srv::UpdateRemoteTaskState>(
          "/v2/update_remote_task_state",
          [this](
              const std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Response>
                  response) { UpdateRemoteTaskState(request, response); });
  remote_control_srv_ = create_service<RemoteControl>(
      "/v2/control_remote_fleet_task",
      [this](const std::shared_ptr<rmw_request_id_t> header,
             const std::shared_ptr<RemoteControl::Request> request) {
        ForwardRemoteControl(header, request);
      });
  v2_list_remote_tasks_srv_ =
      create_service<robot_interfaces_fleet::srv::ListRemoteTasks>(
          "/v2/list_remote_tasks",
          [this](
              const std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Response>
                  response) { ListRemoteTasks(request, response); });
  v2_preview_fleet_station_task_srv_ =
      create_service<robot_interfaces_fleet::srv::PreviewFleetStationTask>(
          "/v2/preview_fleet_station_task",
          [this](
              const std::shared_ptr<
                  robot_interfaces_fleet::srv::PreviewFleetStationTask::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::PreviewFleetStationTask::Response>
                  response) { PreviewFleetStationTask(request, response); });
  v2_submit_fleet_station_task_srv_ =
      create_service<robot_interfaces_fleet::srv::SubmitFleetStationTask>(
          "/v2/submit_fleet_station_task",
          [this](
              const std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Request>
                  request,
              std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Response>
                  response) { SubmitFleetStationTask(request, response); });
  v2_list_business_order_types_srv_ =
      create_service<robot_interfaces_business::srv::ListBusinessOrderTypes>(
          "/v2/list_business_order_types",
          [this](
              const std::shared_ptr<
                  robot_interfaces_business::srv::ListBusinessOrderTypes::Request>,
              std::shared_ptr<robot_interfaces_business::srv::ListBusinessOrderTypes::Response>
                  response) { ListBusinessOrderTypes(response); });
  v2_get_operator_snapshot_srv_ =
      create_service<robot_interfaces_business::srv::GetOperatorSnapshot>(
          "/v2/get_operator_snapshot",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Response>
                  response) { GetOperatorSnapshot(request, response); });
  v2_list_scenario_tasks_srv_ =
      create_service<robot_interfaces_business::srv::ListScenarioTasks>(
          "/v2/list_scenario_tasks",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Response>
                  response) { ListScenarioTasks(request, response); });
  v2_list_scenario_workflows_srv_ =
      create_service<robot_interfaces_business::srv::ListScenarioWorkflows>(
          "/v2/list_scenario_workflows",
          [this](
              const std::shared_ptr<
                  robot_interfaces_business::srv::ListScenarioWorkflows::Request> request,
              std::shared_ptr<robot_interfaces_business::srv::ListScenarioWorkflows::Response>
                  response) { ListScenarioWorkflows(request, response); });
  v2_list_facility_resources_srv_ =
      create_service<robot_interfaces_facility::srv::ListFacilityResources>(
          "/v2/list_facility_resources",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ListFacilityResources::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::ListFacilityResources::Response>
                  response) { ListFacilityResources(request, response); });
  v2_reserve_facility_resource_srv_ =
      create_service<robot_interfaces_facility::srv::ReserveFacilityResource>(
          "/v2/reserve_facility_resource",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ReserveFacilityResource::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_facility::srv::ReserveFacilityResource::Response>
                  response) { ReserveFacilityResource(request, response); });
  v2_release_facility_resource_srv_ =
      create_service<robot_interfaces_facility::srv::ReleaseFacilityResource>(
          "/v2/release_facility_resource",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ReleaseFacilityResource::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_facility::srv::ReleaseFacilityResource::Response>
                  response) { ReleaseFacilityResource(request, response); });
  v2_request_lift_session_srv_ =
      create_service<robot_interfaces_facility::srv::RequestLiftSession>(
          "/v2/request_lift_session",
          [this](
              const std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Response>
                  response) { RequestLiftSession(request, response); });
  v2_release_lift_session_srv_ =
      create_service<robot_interfaces_facility::srv::ReleaseLiftSession>(
          "/v2/release_lift_session",
          [this](
              const std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Response>
                  response) { ReleaseLiftSession(request, response); });
  v2_get_lift_state_srv_ = create_service<robot_interfaces_facility::srv::GetLiftState>(
      "/v2/get_lift_state",
      [this](const std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Request>
                 request,
             std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Response>
                 response) { GetLiftState(request, response); });
  v2_get_door_state_srv_ = create_service<robot_interfaces_facility::srv::GetDoorState>(
      "/v2/get_door_state",
      [this](const std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Request>
                 request,
             std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Response>
                 response) { GetDoorState(request, response); });
  v2_list_docks_srv_ = create_service<robot_interfaces_mission::srv::ListDocks>(
      "/v2/list_docks",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Request>
                 request,
             std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Response>
                 response) { ListDocks(request, response); });
  v2_request_docking_srv_ = create_service<robot_interfaces_mission::srv::RequestDocking>(
      "/v2/request_docking",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Request>
                 request,
             std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Response>
                 response) { RequestDocking(request, response); });
  v2_request_undocking_srv_ =
      create_service<robot_interfaces_mission::srv::RequestUndocking>(
          "/v2/request_undocking",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Response>
                  response) { RequestUndocking(request, response); });
  v2_get_dock_state_srv_ = create_service<robot_interfaces_mission::srv::GetDockState>(
      "/v2/get_dock_state",
      [this](const std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Request>
                 request,
             std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Response>
                 response) { GetDockState(request, response); });
  v2_confirm_load_srv_ = create_service<robot_interfaces_facility::srv::ConfirmLoad>(
      "/v2/confirm_load",
      [this](const std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Request>
                 request,
             std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Response>
                 response) { ConfirmLoad(request, response); });
  v2_confirm_unload_srv_ = create_service<robot_interfaces_facility::srv::ConfirmUnload>(
      "/v2/confirm_unload",
      [this](const std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Request>
                 request,
             std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Response>
                 response) { ConfirmUnload(request, response); });
  v2_set_payload_loaded_srv_ =
      create_service<robot_interfaces_facility::srv::SetPayloadLoaded>(
          "/v2/set_payload_loaded",
          [this](
              const std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Response>
                  response) { SetPayloadLoaded(request, response); });
  v2_execute_top_module_action_srv_ =
      create_service<robot_interfaces_facility::srv::ExecuteTopModuleAction>(
          "/v2/execute_top_module_action",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ExecuteTopModuleAction::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::ExecuteTopModuleAction::Response>
                  response) { ExecuteTopModuleAction(request, response); });
  v2_request_relocalization_srv_ =
      create_service<robot_interfaces_navigation::srv::RequestRelocalization>(
          "/v2/request_relocalization",
          [this](
              const std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Request>
                  request,
              std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Response>
                  response) { RequestRelocalization(request, response); });
  v2_set_initial_pose_from_station_srv_ =
      create_service<robot_interfaces_navigation::srv::SetInitialPoseFromStation>(
          "/v2/set_initial_pose_from_station",
          [this](
              const std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Request>
                  request,
              std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Response>
                  response) { SetInitialPoseFromStation(request, response); });
  v2_set_dynamic_speed_limit_srv_ =
      create_service<robot_interfaces_navigation::srv::SetDynamicSpeedLimit>(
          "/v2/set_dynamic_speed_limit",
          [this](const std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Request>
                     request,
                 std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Response>
                     response) { SetDynamicSpeedLimit(request, response); });
  v2_report_obstacle_blockage_srv_ =
      create_service<robot_interfaces_navigation::srv::ReportObstacleBlockage>(
          "/v2/report_obstacle_blockage",
          [this](const std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Request>
                     request,
                 std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Response>
                     response) { ReportObstacleBlockage(request, response); });
  v2_clear_obstacle_blockage_srv_ =
      create_service<robot_interfaces_navigation::srv::ClearObstacleBlockage>(
          "/v2/clear_obstacle_blockage",
          [this](const std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Request>
                     request,
                 std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Response>
                     response) { ClearObstacleBlockage(request, response); });
  v2_request_charging_srv_ =
      create_service<robot_interfaces_mission::srv::RequestCharging>(
          "/v2/request_charging",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Response>
                  response) { RequestCharging(request, response); });
  v2_request_opportunity_charging_srv_ =
      create_service<robot_interfaces_mission::srv::RequestOpportunityCharging>(
          "/v2/request_opportunity_charging",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::RequestOpportunityCharging::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_mission::srv::RequestOpportunityCharging::Response>
                  response) { RequestOpportunityCharging(request, response); });
  v2_execute_facility_action_srv_ =
      create_service<robot_interfaces_facility::srv::ExecuteFacilityAction>(
          "/v2/execute_facility_action",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ExecuteFacilityAction::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::ExecuteFacilityAction::Response>
                  response) { ExecuteFacilityAction(request, response); });
  v2_request_station_confirmation_srv_ =
      create_service<robot_interfaces_facility::srv::RequestStationConfirmation>(
          "/v2/request_station_confirmation",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::RequestStationConfirmation::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_facility::srv::RequestStationConfirmation::Response>
                  response) { RequestStationConfirmation(request, response); });
  v2_get_pending_confirmations_srv_ =
      create_service<robot_interfaces_facility::srv::GetPendingConfirmations>(
          "/v2/get_pending_confirmations",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::GetPendingConfirmations::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::GetPendingConfirmations::Response>
                  response) { GetPendingConfirmations(request, response); });
  v2_confirm_station_action_srv_ =
      create_service<robot_interfaces_facility::srv::ConfirmStationAction>(
          "/v2/confirm_station_action",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::ConfirmStationAction::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::ConfirmStationAction::Response>
                  response) { ConfirmStationAction(request, response); });
  v2_reject_station_action_srv_ =
      create_service<robot_interfaces_facility::srv::RejectStationAction>(
          "/v2/reject_station_action",
          [this](
              const std::shared_ptr<
                  robot_interfaces_facility::srv::RejectStationAction::Request>
                  request,
              std::shared_ptr<robot_interfaces_facility::srv::RejectStationAction::Response>
                  response) { RejectStationAction(request, response); });
  v2_confirm_pick_srv_ =
      create_service<robot_interfaces_business::srv::ConfirmPick>(
          "/v2/confirm_pick",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Response>
                  response) { ConfirmPick(request, response); });
  v2_confirm_dropoff_srv_ =
      create_service<robot_interfaces_business::srv::ConfirmDropoff>(
          "/v2/confirm_dropoff",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Response>
                  response) { ConfirmDropoff(request, response); });
  v2_report_short_pick_srv_ =
      create_service<robot_interfaces_business::srv::ReportShortPick>(
          "/v2/report_short_pick",
          [this](
              const std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Request>
                  request,
              std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Response>
                  response) { ReportShortPick(request, response); });
  v2_get_order_fulfillment_status_srv_ =
      create_service<robot_interfaces_business::srv::GetOrderFulfillmentStatus>(
          "/v2/get_order_fulfillment_status",
          [this](
              const std::shared_ptr<
                  robot_interfaces_business::srv::GetOrderFulfillmentStatus::Request> request,
              std::shared_ptr<
                  robot_interfaces_business::srv::GetOrderFulfillmentStatus::Response>
                  response) { GetOrderFulfillmentStatus(request, response); });
  v2_submit_station_order_srv_ =
      create_service<robot_interfaces_mission::srv::SubmitStationTransportOrder>(
          "/v2/submit_station_transport_order",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>
                  response) { SubmitStationTransportOrder(request, response); });
  v2_submit_station_order_batch_srv_ =
      create_service<robot_interfaces_mission::srv::SubmitStationOrderBatch>(
          "/v2/submit_station_order_batch",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::SubmitStationOrderBatch::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::SubmitStationOrderBatch::Response>
                  response) { SubmitStationOrderBatch(request, response); });
  v2_cancel_station_order_batch_srv_ =
      create_service<robot_interfaces_mission::srv::CancelStationOrderBatch>(
          "/v2/cancel_station_order_batch",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::CancelStationOrderBatch::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::CancelStationOrderBatch::Response>
                  response) { CancelStationOrderBatch(request, response); });
  v2_submit_station_sequence_srv_ =
      create_service<robot_interfaces_mission::srv::SubmitStationSequenceTask>(
          "/v2/submit_station_sequence_task",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>
                  response) { SubmitStationSequenceTask(request, response); });
  v2_estimate_station_transport_srv_ =
      create_service<robot_interfaces_mission::srv::EstimateStationTransport>(
          "/v2/estimate_station_transport",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::EstimateStationTransport::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::EstimateStationTransport::Response>
                  response) { EstimateStationTransport(request, response); });
  v2_estimate_station_sequence_srv_ =
      create_service<robot_interfaces_mission::srv::EstimateStationSequence>(
          "/v2/estimate_station_sequence",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::EstimateStationSequence::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::EstimateStationSequence::Response>
                  response) { EstimateStationSequence(request, response); });
  return_to_dock_srv_ = create_service<std_srvs::srv::Trigger>(
      "/return_to_dock",
      [this](const std::shared_ptr<std_srvs::srv::Trigger::Request>,
             std::shared_ptr<std_srvs::srv::Trigger::Response> response) {
        RequestDockReturn("manual return-to-dock request", response);
      });
  LoadProfile(nullptr);
  LoadStations(std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>{});
  timer_ = create_wall_timer(200ms, [this]() { Tick(); });
}

bool MissionRunnerNode::RunnerBusy() const {
  if (mission_active_) {
    return true;
  }
  const auto it = station_transport_executions_.find(active_station_transport_id_);
  return it != station_transport_executions_.end() &&
         robot_tasks::IsStationTransportBusy(it->second.state.phase);
}

std::string MissionRunnerNode::ActiveMissionId() const {
  if (!active_station_transport_id_.empty()) {
    return active_station_transport_id_;
  }
  return profile_.has_value() ? profile_->mission_id : "";
}

bool MissionRunnerNode::HasPendingStationTransport() const {
  return std::any_of(
      station_transport_executions_.begin(), station_transport_executions_.end(),
      [](const auto& item) {
        return !robot_tasks::IsStationTransportTerminal(item.second.state.phase);
      });
}

void MissionRunnerNode::RequestPendingStationTransportStartAfterPayloadCleared() {
  if (!payload_loaded_ && queue_running_ && HasPendingStationTransport()) {
    queue_start_requested_ = true;
  }
}

MissionRunnerNode::StationTransportExecutionRecord* MissionRunnerNode::FindActiveStationTransport() {
  const auto it = station_transport_executions_.find(active_station_transport_id_);
  return it == station_transport_executions_.end() ? nullptr : &it->second;
}

const MissionRunnerNode::StationTransportExecutionRecord* MissionRunnerNode::FindActiveStationTransport() const {
  const auto it = station_transport_executions_.find(active_station_transport_id_);
  return it == station_transport_executions_.end() ? nullptr : &it->second;
}

void MissionRunnerNode::LoadProfile(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  const auto profile = robot_tasks::LoadMissionProfile(mission_file_);
  if (!profile.has_value()) {
    profile_.reset();
    SetState("ERROR", "failed to load mission profile: " + mission_file_, false);
    if (response != nullptr) {
      response->success = false;
      response->message = last_message_;
    }
    return;
  }
  profile_ = *profile;
  SetState(
      "READY",
      "loaded mission " + profile_->mission_id + " with " +
          std::to_string(profile_->waypoints.size()) + " waypoint(s)",
      true);
  if (response != nullptr) {
    response->success = true;
    response->message = last_message_;
  }
}

void MissionRunnerNode::StartMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (restart_recovery_required_) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission dispatch requires restart reconciliation";
    }
    return;
  }
  if (dispatch_held_) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission dispatch awaiting explicit release";
    }
    return;
  }
  if (RunnerBusy()) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission already active";
    }
    return;
  }
  if (!mission_queue_.empty()) {
    queue_running_ = true;
    StartNextQueuedMission(response);
    return;
  }
  DispatchMission(response, "mission profile sent");
}

void MissionRunnerNode::EnqueueMission(
    const std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::EnqueueMission::Response>& response) {
  const auto profile = robot_tasks::LoadMissionProfile(request->mission_file);
  if (!profile.has_value()) {
    response->success = false;
    response->message = "failed to load mission profile: " + request->mission_file;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto duplicate_gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          profile->mission_id, "mission", "mission",
          MissionIdActiveOrQueued(profile->mission_id)});
  if (!duplicate_gate.accepted) {
    response->success = false;
    response->message = duplicate_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto preflight = ValidateMissionForQueue(*profile);
  const auto gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          profile->mission_id, "mission", "mission", false, preflight});
  if (!gate.accepted) {
    response->success = false;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto admission = AdmitQueuedMission(
      QueuedMission{*profile, request->mission_file, request->priority,
                    0},
      request->start_if_idle, false, "",
      "queued mission " + profile->mission_id + " priority " +
          std::to_string(request->priority));
  response->success = admission.success;
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::CancelQueuedMission(
    const std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::CancelQueuedMission::Response>& response) {
  const auto mission_id = SanitizeId(request->mission_id);
  if (mission_id.empty()) {
    response->success = false;
    response->message = "mission_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  robot_tasks::QueuedMissionCancelRequest cancel_request;
  cancel_request.queue = mission_queue_;
  cancel_request.mission_id = mission_id;
  cancel_request.cancel_active = request->cancel_active;
  cancel_request.mission_active = RunnerBusy();
  cancel_request.active_mission_id = ActiveMissionId();
  const auto decision = robot_tasks::PlanQueuedMissionCancel(cancel_request);
  const auto result = CommitMissionCancellation(decision.remaining_queue,
      decision.active_cancel_requested, "active mission cancellation requested by id", decision.release_mission_ids);
  if (!result) {
    response->success = false;
    response->message = result.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  response->success = decision.success;
  response->message = decision.message;
  response->queue_size = decision.queue_size;
  if (decision.set_state) {
    SetState(decision.state, decision.state_message, decision.state_recoverable);
  }
}

void MissionRunnerNode::ReprioritizeQueuedMission(
    const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeQueuedMission::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeQueuedMission::Response>& response) {
  const auto mission_id = SanitizeId(request->mission_id);
  if (mission_id.empty()) {
    response->success = false;
    response->message = "mission_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  robot_tasks::QueuedMissionReprioritizeRequest reprioritize_request;
  reprioritize_request.queue = mission_queue_;
  reprioritize_request.mission_id = mission_id;
  reprioritize_request.priority = request->priority;
  reprioritize_request.mission_active = RunnerBusy();
  const auto decision = robot_tasks::PlanQueuedMissionReprioritize(reprioritize_request);
  if (!CommitMissionQueue(decision.remaining_queue)) {
    response->success = false;
    response->message = "cannot persist mission restart state";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->success = decision.success;
  response->queue_size = decision.queue_size;
  response->message = decision.message;
  if (decision.set_state) {
    SetState(decision.state, decision.state_message, decision.state_recoverable);
  }
}

void MissionRunnerNode::ReprioritizeBatch(
    const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::ReprioritizeBatch::Response>& response) {
  std::vector<std::string> mission_ids;
  mission_ids.reserve(request->mission_ids.size());
  for (const auto& mission_id : request->mission_ids) {
    mission_ids.push_back(SanitizeId(mission_id));
  }
  robot_tasks::QueuedMissionBatchReprioritizeRequest reprioritize_request;
  reprioritize_request.queue = mission_queue_;
  reprioritize_request.mission_ids = mission_ids;
  reprioritize_request.priorities = request->priorities;
  reprioritize_request.mission_active = RunnerBusy();
  const auto decision = robot_tasks::PlanQueuedMissionBatchReprioritize(reprioritize_request);
  if (!CommitMissionQueue(decision.remaining_queue)) {
    response->success = false;
    response->message = "cannot persist mission restart state";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->updated_mission_ids = decision.updated_mission_ids;
  response->success = decision.success;
  response->queue_size = decision.queue_size;
  response->message = decision.message;
  if (decision.set_state) {
    SetState(decision.state, decision.state_message, decision.state_recoverable);
  }
}

void MissionRunnerNode::PreemptMission(
    const std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::PreemptMission::Response>& response) {
  const auto profile = robot_tasks::LoadMissionProfile(request->mission_file);
  if (!profile.has_value()) {
    response->success = false;
    response->message = "failed to load mission profile: " + request->mission_file;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto duplicate_gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          profile->mission_id, "mission", "mission",
          MissionIdActiveOrQueued(profile->mission_id)});
  if (!duplicate_gate.accepted) {
    response->success = false;
    response->mission_id = duplicate_gate.mission_id;
    response->message = duplicate_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto preflight = ValidateMissionForQueue(*profile);
  const auto gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          profile->mission_id, "mission", "mission", false, preflight});
  if (!gate.accepted) {
    response->success = false;
    response->mission_id = gate.mission_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const bool had_active_mission = RunnerBusy();
  const auto admission = AdmitQueuedMission(
      QueuedMission{*profile, request->mission_file, request->priority,
                    0},
      true, true, "preempting active mission for " + profile->mission_id,
      had_active_mission ? "preempt mission queued and active cancel requested"
                         : "preempt mission queued to start",
      false);
  response->success = admission.success;
  response->mission_id = profile->mission_id;
  response->message = admission.message;
  response->queue_size = admission.queue_size;
}

robot_tasks::MissionPreflightConfig MissionRunnerNode::MakePreflightConfig() const {
  return MakePreflightConfig(0.0, 0.0);
}

robot_tasks::MissionPreflightConfig MissionRunnerNode::MakePreflightConfig(
    const double requested_speed_mps, const double requested_battery_voltage) const {
  robot_tasks::MissionPreflightConfig config;
  config.enabled = preflight_enabled_;
  config.map_name = preflight_map_name_;
  config.default_speed_limit_mps = preflight_default_speed_limit_mps_;
  config.nominal_speed_mps = RequestedOrDefaultSpeed(requested_speed_mps);
  config.battery_voltage = requested_battery_voltage > 0.0
                                ? requested_battery_voltage
                                : (current_battery_voltage_ > 0.0
                                       ? current_battery_voltage_
                                       : dock_low_battery_voltage_ + 2.0);
  config.battery_drop_per_meter = estimate_battery_drop_per_meter_;
  config.minimum_battery_voltage = estimate_min_battery_voltage_;
  config.require_station_route = preflight_require_station_route_;
  return config;
}

robot_tasks::MissionPreflightResult MissionRunnerNode::ValidateMissionForQueue(
    const robot_tasks::MissionProfile& profile) const {
  const robot_navigation::ZoneCatalog zone_catalog(preflight_zones_file_);
  return robot_tasks::ValidateMissionPreflight(
      profile, zone_catalog, MakePreflightConfig(),
      PreferredPathDistanceOverride(profile, std::nullopt));
}

robot_tasks::MissionPreflightResult MissionRunnerNode::ValidateStationMissionForQueue(
    const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
    const std::string& pickup_station, const std::string& dropoff_station) const {
  const robot_navigation::ZoneCatalog zone_catalog(preflight_zones_file_);
  return robot_tasks::ValidateStationTransportPreflight(
      profile, catalog, pickup_station, dropoff_station, zone_catalog, MakePreflightConfig(),
      TryComputeNav2PathDistance(profile));
}

bool MissionRunnerNode::MissionIdActiveOrQueued(const std::string& mission_id) const {
  const auto transport = station_transport_executions_.find(mission_id);
  if (transport != station_transport_executions_.end() &&
      !robot_tasks::IsStationTransportTerminal(transport->second.state.phase)) {
    return true;
  }
  if (RunnerBusy() && ActiveMissionId() == mission_id) {
    return true;
  }
  return robot_tasks::MissionIdQueued(mission_queue_, mission_id);
}

std::unordered_set<std::string> MissionRunnerNode::ActiveOrQueuedMissionIds() const {
  std::unordered_set<std::string> mission_ids;
  if (RunnerBusy() && !ActiveMissionId().empty()) {
    mission_ids.insert(ActiveMissionId());
  }
  for (const auto& mission : mission_queue_) {
    mission_ids.insert(mission.profile.mission_id);
  }
  for (const auto& item : station_transport_executions_) {
    if (!robot_tasks::IsStationTransportTerminal(item.second.state.phase)) {
      mission_ids.insert(item.first);
    }
  }
  return mission_ids;
}

void MissionRunnerNode::SortMissionQueue() {
  robot_tasks::SortMissionQueue(mission_queue_);
}

MissionRunnerNode::CancelResult MissionRunnerNode::ApplyQueuedMissionStartPolicy(
    const bool start_if_idle, const bool preempt_current, const std::string& message,
    std::vector<QueuedMission> queue, const std::uint64_t sequence) {
  robot_tasks::QueuedMissionStartRequest request;
  request.start_if_idle = start_if_idle;
  request.preempt_current = preempt_current;
  request.mission_active = RunnerBusy();
  robot_tasks::QueuedMissionStartBehaviorTreeInput input;
  input.request = request;
  const auto start_result = robot_tasks::TickQueuedMissionStartBehaviorTree(input);
  const auto& decision = start_result.decision;
  if (decision.cancel_active) {
    return RequestActiveMissionCancel(message, std::move(queue), sequence);
  }
  if (!CommitMissionQueue(std::move(queue))) {
    return {CancelOutcome::kPersistenceFailed, "cannot persist mission restart state"};
  }
  next_queue_sequence_ = sequence;
  if (decision.run_queue) {
    queue_running_ = true;
  }
  if (decision.request_queue_start) {
    queue_start_requested_ = true;
  }
  return {CancelOutcome::kCommitted, message};
}

bool MissionRunnerNode::CommitMissionQueue(std::vector<QueuedMission> candidate) {
  mission_queue_.swap(candidate);
  if (PersistRestartState()) {
    return true;
  }
  mission_queue_.swap(candidate);
  return false;
}

robot_tasks::MissionQueueAdmissionDecision MissionRunnerNode::AdmitQueuedMissions(
    const std::vector<QueuedMission>& missions, const bool start_if_idle,
    const bool preempt_current, const std::string& active_cancel_message,
    const std::string& response_message, const bool set_state_when_idle) {
  robot_tasks::MissionQueueAdmissionDecision failure;
  failure.success = false;
  failure.queue_size = static_cast<int>(mission_queue_.size());
  if (missions.size() > std::numeric_limits<std::uint64_t>::max() - next_queue_sequence_) {
    failure.message = "mission queue sequence exhausted";
    return failure;
  }
  auto candidate = mission_queue_;
  auto sequence = next_queue_sequence_;
  std::unordered_set<std::string> seen_ids;
  if (RunnerBusy() && !ActiveMissionId().empty()) {
    seen_ids.insert(ActiveMissionId());
  }
  for (const auto& existing : mission_queue_) {
    seen_ids.insert(existing.profile.mission_id);
  }
  for (auto mission : missions) {
    if (!seen_ids.insert(mission.profile.mission_id).second) {
      failure.message = "mission already active or queued: " + mission.profile.mission_id;
      return failure;
    }
    if (!pending_workflow_order_id_.empty() && mission.profile.workflow_order_id.empty()) {
      mission.profile.workflow_order_id = pending_workflow_order_id_;
    }
    if (!pending_batch_id_.empty() && mission.profile.batch_id.empty()) {
      mission.profile.batch_id = pending_batch_id_;
    }
    if (!pending_order_id_.empty() && mission.profile.order_id.empty()) {
      mission.profile.order_id = pending_order_id_;
    }
    mission.sequence = sequence++;
    candidate.push_back(std::move(mission));
  }
  robot_tasks::SortMissionQueue(candidate);
  const auto result = ApplyQueuedMissionStartPolicy(
      start_if_idle, preempt_current, active_cancel_message, std::move(candidate), sequence);
  if (!result) {
    failure.message = result.message;
    return failure;
  }

  robot_tasks::MissionQueueAdmissionRequest request;
  request.mission_active = RunnerBusy();
  request.queue_size = mission_queue_.size();
  request.message = response_message;
  request.set_state_when_idle = set_state_when_idle;
  return robot_tasks::PlanMissionQueueAdmission(request);
}

robot_tasks::MissionQueueAdmissionDecision MissionRunnerNode::AdmitQueuedMission(
    const QueuedMission& mission, const bool start_if_idle, const bool preempt_current,
    const std::string& active_cancel_message, const std::string& response_message,
    const bool set_state_when_idle) {
  return AdmitQueuedMissions(
      std::vector<QueuedMission>{mission}, start_if_idle, preempt_current,
      active_cancel_message, response_message, set_state_when_idle);
}

void MissionRunnerNode::ApplyMissionQueueAdmissionState(
    const robot_tasks::MissionQueueAdmissionDecision& decision) {
  if (decision.set_state) {
    SetState(decision.state, decision.state_message, decision.state_recoverable);
  }
}

void MissionRunnerNode::ReleaseDispatchHold(
    const ReleaseMissionDispatchHold::Request& request,
    ReleaseMissionDispatchHold::Response& response) {
  robot_tasks::MissionQueueBehaviorTreeInput input;
  input.queue = mission_queue_;
  input.paused_order_ids = paused_workflow_orders_;
  const auto dispatch = robot_tasks::TickMissionQueueBehaviorTree(input);
  if (restart_recovery_required_) {
    response.held = true;
    response.success = request.mission_id.empty();
    response.message = "mission dispatch requires restart reconciliation";
    return;
  }
  response.held = dispatch_held_;
  response.hold_generation = dispatch_hold_generation_;
  if (dispatch.success && dispatch.dispatch.mission.has_value()) {
    response.candidate_mission_id = dispatch.dispatch.mission->profile.mission_id;
    response.queue_sequence = dispatch.dispatch.mission->sequence;
  }
  if (request.mission_id.empty()) {
    response.success = true;
    response.message = dispatch_held_ ? "mission dispatch awaiting release" : "no dispatch hold";
    return;
  }
  if (!dispatch_held_ || RunnerBusy() ||
      request.hold_generation != response.hold_generation ||
      request.mission_id != response.candidate_mission_id ||
      request.queue_sequence != response.queue_sequence) {
    response.message = "dispatch hold or candidate changed, or cancellation is in progress";
    return;
  }
  if (safety_obstacle_blocked_ ||
      (localization_pause_on_lost_ && !localization_localized_)) {
    response.message = "dispatch hold remains active while a hazard is present or localization is unknown";
    return;
  }

  auto start_result = std::make_shared<std_srvs::srv::Trigger::Response>();
  dispatch_held_ = false;
  StartNextQueuedMission(start_result);
  dispatch_held_ = !start_result->success;
  response.held = dispatch_held_;
  response.success = start_result->success;
  response.message = start_result->message;
}

bool MissionRunnerNode::TakeQueuedMission(
    const robot_tasks::MissionQueueDispatchResult& dispatch,
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (!restart_checkpoint_enabled_) {
    mission_queue_ = dispatch.remaining_queue;
    return true;
  }
  auto previous_queue = std::move(mission_queue_);
  mission_queue_ = dispatch.remaining_queue;
  checkpoint_dispatch_id_ = dispatch.mission->profile.mission_id;
  const bool saved = PersistRestartState();
  checkpoint_dispatch_id_.clear();
  if (!saved) {
    mission_queue_ = std::move(previous_queue);
    if (response) {
      response->success = false;
      response->message = "cannot persist queue dispatch";
    }
  }
  return saved;
}

void MissionRunnerNode::StartNextQueuedMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (restart_recovery_required_) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission dispatch requires restart reconciliation";
    }
    return;
  }
  if (dispatch_held_) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission dispatch awaiting explicit release";
    }
    return;
  }
  robot_tasks::MissionQueueBehaviorTreeInput input;
  input.queue = mission_queue_;
  input.paused_order_ids = paused_workflow_orders_;
  const auto queue_dispatch = robot_tasks::TickMissionQueueBehaviorTree(input);
  const auto& dispatch = queue_dispatch.dispatch;

  if (dispatch.queue_empty) {
    queue_running_ = false;
    if (response != nullptr) {
      response->success = false;
      response->message = "mission queue is empty";
    }
    return;
  }
  if (dispatch.all_paused) {
    queue_start_requested_ = false;
    if (response != nullptr) {
      response->success = false;
      response->message = "all queued workflow missions are paused";
    }
    SetState("WORKFLOW_PAUSED", "all queued workflow missions are paused", true);
    return;
  }
  if (!queue_dispatch.success || !dispatch.mission.has_value()) {
    if (response != nullptr) {
      response->success = false;
      response->message = dispatch.message.empty() ? "failed to dispatch queued mission"
                                                   : dispatch.message;
    }
    return;
  }

  const auto transport =
      station_transport_executions_.find(dispatch.mission->profile.mission_id);
  if (transport != station_transport_executions_.end() &&
      !robot_tasks::IsStationTransportTerminal(transport->second.state.phase)) {
    if (payload_loaded_) {
      queue_running_ = true;
      queue_start_requested_ = false;
      if (response != nullptr) {
        response->success = false;
        response->message =
            "station transport pickup requires an empty robot payload";
      }
      SetState(
          "QUEUED", "station transport waiting for the robot payload to be emptied",
          true);
      return;
    }

    if (!TakeQueuedMission(dispatch, response)) {
      return;
    }
    profile_ = transport->second.pickup_profile;
    mission_file_ = dispatch.mission->mission_file;
    active_station_transport_id_ = transport->first;
    std::string dispatch_message;
    const bool sent = DispatchStationTransportLeg(
        transport->first, robot_tasks::StationTransportLeg::kPickup,
        &dispatch_message);
    if (response != nullptr) {
      response->success = sent;
      response->message = dispatch_message;
    }
    return;
  }

  if (!TakeQueuedMission(dispatch, response)) {
    return;
  }
  profile_ = dispatch.mission->profile;
  mission_file_ = dispatch.mission->mission_file;
  DispatchMission(response, "queued mission profile sent");
}

void MissionRunnerNode::DispatchMission(const std::shared_ptr<std_srvs::srv::Trigger::Response>& response,
                     const std::string& accepted_message) {
  paused_.Reset();
  cancellation_requested_ = false;
  current_goal_handle_.reset();
  if (!profile_.has_value()) {
    LoadProfile(nullptr);
  }
  if (!profile_.has_value()) {
    if (response != nullptr) {
      response->success = false;
      response->message = last_message_;
    }
    return;
  }
  if (active_recovery_mission_id_ != profile_->mission_id) {
    active_recovery_mission_id_ = profile_->mission_id;
    current_failure_retry_count_ = 0;
  }
  if (!action_client_->wait_for_action_server(std::chrono::milliseconds(server_timeout_ms_))) {
    SetState("ERROR", "navigate sequence action server unavailable", true);
    if (response != nullptr) {
      response->success = false;
      response->message = last_message_;
    }
    return;
  }

  SendMissionGoal(BuildMissionGoal(*profile_), response, accepted_message);
}

NavigateSequence::Goal MissionRunnerNode::BuildMissionGoal(const robot_tasks::MissionProfile& profile) {
  NavigateSequence::Goal goal;
  goal.loop = profile.loop;
  for (const auto& waypoint : profile.waypoints) {
    geometry_msgs::msg::PoseStamped pose;
    pose.header.stamp = now();
    pose.header.frame_id = profile.frame_id;
    pose.pose.position.x = waypoint.x;
    pose.pose.position.y = waypoint.y;
    pose.pose.orientation = QuaternionFromYaw(waypoint.yaw);
    goal.goals.push_back(pose);
  }
  return goal;
}

void MissionRunnerNode::SendMissionGoal(const NavigateSequence::Goal& goal,
                     const std::shared_ptr<std_srvs::srv::Trigger::Response>& response,
                     const std::string& accepted_message) {
  if (action_lifecycle_ && action_lifecycle_->HasControlledWait("navigate_sequence")) {
    if (motion_epoch_sync_) {
      motion_epoch_sync_->Seal(true);
    }
    if (response) {
      response->success = false;
      response->message = "previous navigation goal cancellation still pending";
    }
    return;
  }
  const auto navigation_generation = ++navigation_generation_;
  ++motion_epoch_;
  const auto lifecycle_token = action_lifecycle_->StartRequest("navigate_sequence");
  auto options = rclcpp_action::Client<NavigateSequence>::SendGoalOptions();
  // 发出、受理、拒绝各一行（连同导航序列服务收到时那一行）：目标卡住时才分得清丢在哪一段
  // （acceptance-suite-rework design D20）。
  const std::string mission_id = profile_.has_value() ? profile_->mission_id : "";
  options.goal_response_callback =
      [this, mission_id, navigation_generation, lifecycle_token](
          GoalHandleNavigateSequence::SharedPtr goal_handle) {
    action_lifecycle_->OnGoalResponse("navigate_sequence", lifecycle_token, goal_handle);
    if (navigation_generation != navigation_generation_) {
      return;
    }
    RCLCPP_INFO(get_logger(), "mission goal %s: id=%s", goal_handle ? "accepted" : "rejected",
                mission_id.c_str());
    if (!goal_handle) {
      mission_active_ = false;
      current_goal_handle_.reset();
      SetState("ERROR", "navigate sequence rejected mission profile", true);
      return;
    }
    current_goal_handle_ = goal_handle;
    PersistRestartState();
    if (cancellation_requested_) {
      action_lifecycle_->HaltSlot("navigate_sequence");
      return;
    }
    if (paused_.RunnerPaused()) {
      UpdateSequencePause(true);
    }
    if (!paused_.paused()) {
      SetState("RUNNING", "mission accepted by navigate sequence", true);
    }
  };
  options.result_callback = [this, mission_id, navigation_generation, lifecycle_token](
                                const GoalHandleNavigateSequence::WrappedResult& result) {
    action_lifecycle_->OnTerminal("navigate_sequence", lifecycle_token);
    if (navigation_generation != navigation_generation_) {
      return;
    }
    const auto dock_profile = LoadDockProfile(nullptr);
    const std::string& completed_mission_id = mission_id;
    const bool completed_dock =
        !completed_mission_id.empty() &&
        ((dock_profile.has_value() && completed_mission_id == dock_profile->mission_id) ||
         dock_by_mission_.find(completed_mission_id) != dock_by_mission_.end());
    mission_active_ = false;
    paused_.Reset();
    current_goal_handle_.reset();
    robot_tasks::MissionResultWorkflowInput result_input;
    result_input.code = ToMissionActionResultCode(result);
    result_input.result_success = result.result && result.result->success;
    result_input.result_message = result.result ? result.result->message : "";
    result_input.cancellation_requested = cancellation_requested_;
    result_input.completed_dock = completed_dock;
    const auto mission_result = robot_tasks::TickMissionResultBehaviorTree(result_input);
    if (!mission_result.success) {
      SetState("ERROR", "mission result behavior tree failed", true);
      return;
    }
    const auto& result_decision = mission_result.decision;

    if (!ApplyMissionResultDecision(
            result_decision, completed_mission_id, completed_dock)) {
      return;
    }
    ApplyMissionResultPostActions(result_decision, completed_dock, dock_profile);
  };
  options.feedback_callback =
      [this, navigation_generation, lifecycle_token](
          GoalHandleNavigateSequence::SharedPtr,
          const std::shared_ptr<const NavigateSequence::Feedback> feedback) {
        if (!action_lifecycle_->IsCurrentFeedback("navigate_sequence", lifecycle_token) ||
            navigation_generation != navigation_generation_ || cancellation_requested_) {
          return;
        }
        current_goal_index_ = feedback->current_goal_index;
        if (ManagedResumePending()) {
          return;
        }
        ObserveSequencePause(feedback->state == "paused");
        if (feedback->state == "paused") {
          SetState("PAUSED", feedback->message, true);
        } else if (paused_.paused()) {
          SetState("PAUSED", feedback->state + ": " + feedback->message, true);
        } else {
          SetState("RUNNING", feedback->state + ": " + feedback->message, true);
        }
      };

  mission_active_ = true;
  autostart_sent_ = true;
  SetState("STARTING", "sending mission profile to navigate sequence", true);
  RCLCPP_INFO(get_logger(), "mission goal sent: id=%s waypoints=%zu", mission_id.c_str(),
              goal.goals.size());
  action_client_->async_send_goal(goal, options);
  if (response != nullptr) {
    response->success = true;
    response->message = accepted_message;
  }
}

bool MissionRunnerNode::ApplyMissionResultDecision(
    const robot_tasks::MissionResultWorkflowDecision& result_decision,
    const std::string& completed_mission_id, const bool completed_dock) {
  // 释放会清掉任务到设施的映射，记日志用的资源号要先取。
  const auto facility_it = facility_resource_by_mission_.find(completed_mission_id);
  const std::string facility_id =
      facility_it == facility_resource_by_mission_.end() ? "" : facility_it->second;
  if (result_decision.clear_cancellation_requested) {
    cancellation_requested_ = false;
  }
  if (result_decision.mark_docking_terminal) {
    MarkDockingMissionTerminal(
        completed_mission_id, result_decision.docking_terminal_state,
        result_decision.docking_terminal_message);
  }
  if (result_decision.release_all_resources) {
    ReleaseAllResourcesForMission(completed_mission_id);
  } else if (result_decision.release_route_locks) {
    traffic_service_->ReleaseRouteLocksForMission(completed_mission_id);
  }

  if (result_decision.probe_docking_contact_failure) {
    if (HandleDockingContactFailure(completed_mission_id)) {
      LogMissionResult(result_decision, completed_mission_id, facility_id);
      HandleMissionFailure("docking contact failed", false);
      return false;
    }
  }
  if (result_decision.reset_failure_retry_count) {
    current_failure_retry_count_ = 0;
  }
  if (result_decision.mark_resource_occupied) {
    MarkResourceOccupiedForMission(completed_mission_id);
  }
  if (result_decision.complete_docking) {
    CompleteDockingMission(completed_mission_id);
  }

  LogMissionResult(result_decision, completed_mission_id, facility_id);
  if (result_decision.handle_failure) {
    HandleMissionFailure(result_decision.failure_message, completed_dock);
  } else {
    SetState(result_decision.state, result_decision.state_message, result_decision.recoverable);
  }

  return true;
}

void MissionRunnerNode::LogMissionResult(
    const robot_tasks::MissionResultWorkflowDecision& decision, const std::string& mission_id,
    const std::string& facility_id) const {
  std::string facility = "-";
  if (!facility_id.empty()) {
    const auto it = facility_reservations_.find(facility_id);
    facility = facility_id + "=" +
               (it == facility_reservations_.end()
                    ? std::string("available")
                    : it->second.status + " holder=" + it->second.holder_id);
  }
  RCLCPP_INFO(
      get_logger(),
      "mission result: id=%s branch=%s release_all=%d release_route=%d mark_occupied=%d "
      "facility=%s",
      mission_id.c_str(), decision.branch.c_str(), decision.release_all_resources,
      decision.release_route_locks, decision.mark_resource_occupied, facility.c_str());
}

void MissionRunnerNode::Tick() {
  RecoverNavigationPause();
  ReconcileSequencePause();
  ExpireRemoteControlRequests();
  robot_tasks::MissionRuntimeBehaviorTreeInput input;
  input.tick.autostart = autostart_ && !dispatch_held_ && !restart_recovery_required_;
  input.tick.autostart_sent = autostart_sent_;
  input.tick.mission_active = RunnerBusy();
  input.tick.queue_start_requested = queue_start_requested_ && !dispatch_held_ && !restart_recovery_required_;
  const auto runtime_tick = robot_tasks::TickMissionRuntimeBehaviorTree(input);
  if (!runtime_tick.success) {
    RCLCPP_WARN_THROTTLE(
        get_logger(), *get_clock(), 5000, "mission runtime behavior tree failed");
  }
  if (runtime_tick.success && runtime_tick.decision.start_default_mission) {
    StartMission(nullptr);
  }
  if (runtime_tick.success && runtime_tick.decision.start_queued_mission &&
      !RunnerBusy()) {
    if (runtime_tick.decision.clear_queue_start_request) {
      queue_start_requested_ = false;
    }
    StartNextQueuedMission(nullptr);
  }
  PublishState();
  PublishPayloadState();
  PublishLocalizationHealth();
  PublishSafetyState();
  ExpireStationConfirmations();
}

void MissionRunnerNode::SetState(const std::string& state, const std::string& message, const bool recoverable) {
  previous_state_ = current_state_;
  current_state_ = state;
  last_message_ = message;
  recoverable_ = recoverable;
  RecordMissionEvent();
  PublishState();
}

void MissionRunnerNode::RecordMissionEventFor(const std::string& mission_id, const std::string& state,
                           const std::string& previous_state, const std::string& message,
                           const bool recoverable) {
  robot_tasks::AppendMissionEvent(
      mission_events_,
      robot_tasks::MakeMissionEvent(
          std::to_string(now().seconds()), mission_id, state, previous_state, message,
          recoverable),
      500U);
}

void MissionRunnerNode::RecordMissionEvent() {
  robot_tasks::AppendMissionEvent(
      mission_events_,
      robot_tasks::MakeMissionEvent(
          std::to_string(now().seconds()),
          profile_.has_value() ? profile_->mission_id : "", current_state_, previous_state_,
          last_message_, recoverable_),
      500U);
}

void MissionRunnerNode::PublishState() {
  PersistRestartState();
  robot_interfaces::msg::RobotState state;
  state.header.stamp = now();
  state.state = current_state_;
  state.previous_state = previous_state_;
  state.active_goal_id = profile_.has_value() ? profile_->mission_id : "";
  state.message = last_message_;
  state.recoverable = recoverable_;
  state_pub_->publish(state);
}

void MissionRunnerNode::UpdateTrafficEnvelopeFromPose(
    const geometry_msgs::msg::PoseWithCovarianceStamped& pose) {
  if (!traffic_service_) {
    return;
  }
  const auto& p = pose.pose.pose.position;
  const auto& q = pose.pose.pose.orientation;
  if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(q.x) ||
      !std::isfinite(q.y) || !std::isfinite(q.z) || !std::isfinite(q.w)) {
    return;
  }
  const double siny_cosp = 2.0 * (q.w * q.z + q.x * q.y);
  const double cosy_cosp = 1.0 - 2.0 * (q.y * q.y + q.z * q.z);
  const double yaw = std::atan2(siny_cosp, cosy_cosp);
  if (!std::isfinite(yaw)) {
    return;
  }
  robot_tasks::RobotEnvelopeSample sample;
  sample.footprint = robot_tasks::TrafficService::BuildInflatedFootprint(
      p.x, p.y, yaw, traffic_footprint_half_length_m_, traffic_footprint_half_width_m_,
      traffic_footprint_rear_overhang_m_, traffic_footprint_inflation_m_);
  sample.stamp_s = traffic_service_->NowSeconds();
  sample.clock_valid = true;
  traffic_service_->UpdateRobotEnvelopeSample(robot_id_, sample);
}

int main(int argc, char** argv) {
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<MissionRunnerNode>());
  rclcpp::shutdown();
  return 0;
}
