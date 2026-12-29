#include "mission_runner_node.hpp"

using namespace std::chrono_literals;
using robot_tasks::SanitizeId;

bool MissionRunnerNode::MissionBelongsToWorkflowOrder(
    const std::string& mission_id, const std::string& order_id) const {
  return robot_tasks::MissionBelongsToWorkflowOrder(mission_id, order_id);
}

void MissionRunnerNode::CancelWorkflow(
    const std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::CancelWorkflow::Response>& response) {
  const auto order_id = SanitizeId(request->order_id);
  if (order_id.empty()) {
    response->success = false;
    response->message = "order_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto decision = robot_tasks::PlanWorkflowCancel(
      robot_tasks::WorkflowCancelRequest{
          order_id, request->cancel_active, mission_queue_,
          robot_tasks::WorkflowActiveMission{
              RunnerBusy(), paused_.paused(), ActiveMissionId(),
              profile_.has_value() ? profile_->workflow_order_id : "",
              profile_.has_value() ? profile_->ownership_ambiguous : false}});
  const auto result = CommitMissionCancellation(decision.remaining_queue,
      decision.active_cancel_requested, "workflow cancellation requested for " + order_id, decision.canceled_mission_ids);
  if (!result) {
    response->success = false;
    response->message = result.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->canceled_mission_ids = decision.canceled_mission_ids;
  response->active_cancel_requested = decision.active_cancel_requested;

  response->queue_size = static_cast<int>(mission_queue_.size());
  response->success = decision.success;
  response->message = decision.message;
  if (response->success && !RunnerBusy()) {
    SetState("QUEUED", response->message, true);
  }
}

void MissionRunnerNode::PauseWorkflow(
    const std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::PauseWorkflow::Response>& response) {
  const auto order_id = SanitizeId(request->order_id);
  if (order_id.empty()) {
    response->success = false;
    response->message = "order_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto decision = robot_tasks::PlanWorkflowPause(
      robot_tasks::WorkflowPauseRequest{
          order_id, request->pause_active, mission_queue_, paused_workflow_orders_,
          robot_tasks::WorkflowActiveMission{
              RunnerBusy(), paused_.paused(), ActiveMissionId(),
              profile_.has_value() ? profile_->workflow_order_id : "",
              profile_.has_value() ? profile_->ownership_ambiguous : false}});
  auto previous_workflows = paused_workflow_orders_;
  const auto previous_pause = paused_;
  paused_workflow_orders_ = decision.paused_order_ids;
  if (decision.active_pause_requested) {
    paused_.Set(robot_tasks::PauseSource::kWorkflow, true);
  }
  const bool saved = decision.active_pause_requested && mission_active_
                         ? UpdateSequencePause(paused_.RunnerPaused(), true)
                         : PersistRestartState();
  if (!saved) {
    paused_workflow_orders_.swap(previous_workflows);
    paused_ = previous_pause;
    response->success = false;
    response->message = "cannot persist mission restart state";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->affected_mission_ids = decision.affected_mission_ids;
  response->active_pause_requested = decision.active_pause_requested;

  if (decision.active_pause_requested) {
    SetState("PAUSED", "workflow pause requested for " + order_id, true);
  }

  if (decision.success) {
    if (decision.clear_queue_start_requested) {
      queue_start_requested_ = false;
    }
    response->success = true;
    response->message = decision.message;
  } else {
    response->success = false;
    response->message = decision.message;
  }
  response->queue_size = static_cast<int>(mission_queue_.size());
  if (response->success && !RunnerBusy()) {
    SetState("WORKFLOW_PAUSED", response->message, true);
  }
}

void MissionRunnerNode::ResumeWorkflow(
    const std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ResumeWorkflow::Response>& response) {
  const auto order_id = SanitizeId(request->order_id);
  if (order_id.empty()) {
    response->success = false;
    response->message = "order_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto decision = robot_tasks::PlanWorkflowResume(
      robot_tasks::WorkflowResumeRequest{
          order_id, request->resume_active, mission_queue_, paused_workflow_orders_,
          robot_tasks::WorkflowActiveMission{
              RunnerBusy(), paused_.Has(robot_tasks::PauseSource::kWorkflow), ActiveMissionId(),
              profile_.has_value() ? profile_->workflow_order_id : "",
              profile_.has_value() ? profile_->ownership_ambiguous : false}});
  auto previous_workflows = paused_workflow_orders_;
  const auto previous_pause = paused_;
  paused_workflow_orders_ = decision.paused_order_ids;
  if (decision.active_resume_requested) {
    paused_.Set(robot_tasks::PauseSource::kWorkflow, false);
  }
  const bool saved = decision.active_resume_requested && mission_active_
                         ? UpdateSequencePause(paused_.RunnerPaused(), true)
                         : PersistRestartState();
  if (!saved) {
    paused_workflow_orders_.swap(previous_workflows);
    paused_ = previous_pause;
    response->success = false;
    response->message = "cannot persist mission restart state";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->affected_mission_ids = decision.affected_mission_ids;
  response->active_resume_requested = decision.active_resume_requested;

  if (decision.active_resume_requested) {
    if (!paused_.paused()) {
      SetState(ResumeDisplayState(), "workflow resume requested for " + order_id, true);
    }
  }

  if (decision.success) {
    queue_running_ = queue_running_ || decision.queue_running;
    queue_start_requested_ = queue_start_requested_ || decision.queue_start_requested;
    response->success = true;
    response->message = decision.message;
  } else {
    response->success = false;
    response->message = decision.message;
  }
  response->queue_size = static_cast<int>(mission_queue_.size());
}

void MissionRunnerNode::GetWorkflowStatus(
    const std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::GetWorkflowStatus::Response>& response) const {
  const auto order_id = SanitizeId(request->order_id);
  response->order_id = order_id;
  if (order_id.empty()) {
    response->success = false;
    response->message = "order_id is empty";
    response->state = "INVALID";
    return;
  }

  const auto snapshot = robot_tasks::BuildWorkflowStatusSnapshot(
      robot_tasks::WorkflowStatusRequest{
          order_id, mission_queue_,
          robot_tasks::WorkflowActiveMission{
              RunnerBusy(), paused_.paused(), ActiveMissionId(),
              profile_.has_value() ? profile_->workflow_order_id : "",
              profile_.has_value() ? profile_->ownership_ambiguous : false},
          paused_workflow_orders_, mission_events_, current_state_});
  response->queued_mission_ids = snapshot.queued_mission_ids;
  response->running_mission_id = snapshot.running_mission_id;
  response->finished_mission_ids = snapshot.finished_mission_ids;
  response->paused = snapshot.paused;
  response->total_steps = snapshot.total_steps;
  response->finished_steps = snapshot.finished_steps;
  response->queued_steps = snapshot.queued_steps;
  response->state = snapshot.state;
  response->success = snapshot.success;
  response->message = snapshot.message;
}

void MissionRunnerNode::SubmitBusinessOrder(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitBusinessOrder::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitBusinessOrder::Response>& response) {
  const auto business_order_id = SanitizeId(request->business_order_id);
  const auto business_type = SanitizeId(request->business_type);
  response->queue_size = static_cast<int>(mission_queue_.size());

  std::string message;
  const auto business_catalog = LoadBusinessOrders(&message);
  const auto decision = robot_tasks::PlanBusinessOrderSubmit(
      robot_tasks::BusinessOrderSubmitRequest{
          business_order_id, business_type, request->priority, request->start_if_idle,
          request->preempt_current},
      business_catalog.has_value() ? &*business_catalog : nullptr,
      message);
  response->business_order_id = decision.business_order_id;
  response->business_type = decision.business_type;
  response->routed_service = decision.routed_service;
  response->routed_scenario_id = decision.routed_scenario_id;
  response->routed_workflow_id = decision.routed_workflow_id;
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    return;
  }

  auto workflow_request =
      std::make_shared<robot_interfaces_business::srv::SubmitScenarioWorkflow::Request>();
  workflow_request->scenario_id = decision.routed_scenario_id;
  workflow_request->workflow_id = decision.routed_workflow_id;
  workflow_request->order_id = decision.workflow_order_id;
  workflow_request->priority = decision.priority;
  workflow_request->start_if_idle = decision.start_if_idle;
  workflow_request->preempt_current = decision.preempt_current;
  auto workflow_response =
      std::make_shared<robot_interfaces_business::srv::SubmitScenarioWorkflow::Response>();
  SubmitScenarioWorkflow(workflow_request, workflow_response);

  response->success = workflow_response->success;
  response->mission_ids = workflow_response->mission_ids;
  response->queued_count = workflow_response->queued_count;
  response->queue_size = workflow_response->queue_size;
  response->message = workflow_response->success
                          ? decision.message + ": " + workflow_response->message
                          : "business order rejected by scenario workflow chain: " +
                                workflow_response->message;
}

std::optional<robot_tasks::BusinessOrderCatalog> MissionRunnerNode::LoadBusinessOrders(
    std::string* message) const {
  const auto catalog = robot_tasks::LoadBusinessOrderCatalog(business_order_file_);
  if (!catalog.has_value()) {
    if (message != nullptr) {
      *message = "failed to load business order catalog: " + business_order_file_;
    }
    return std::nullopt;
  }
  return catalog;
}

void MissionRunnerNode::ListBusinessOrderTypes(const std::shared_ptr<robot_interfaces_business::srv::ListBusinessOrderTypes::Response>& response) const {
  std::string message;
  const auto catalog = LoadBusinessOrders(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  for (const auto& order_type : catalog->order_types) {
    response->business_types.push_back(order_type.business_type);
    response->scenario_ids.push_back(order_type.scenario_id);
    response->workflow_ids.push_back(order_type.workflow_id);
    response->labels.push_back(order_type.label);
  }
  response->success = true;
  response->message =
      "loaded " + std::to_string(response->business_types.size()) +
      " business order type(s)";
}

std::optional<robot_tasks::ScenarioCatalog> MissionRunnerNode::LoadScenarios(std::string* message) const {
  const auto catalog = robot_tasks::LoadScenarioCatalog(scenario_file_);
  if (!catalog.has_value()) {
    if (message != nullptr) {
      *message = "failed to load scenario catalog: " + scenario_file_;
    }
    return std::nullopt;
  }
  return catalog;
}

void MissionRunnerNode::ListScenarioTasks(
    const std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ListScenarioTasks::Response>& response) {
  std::string message;
  const auto catalog = LoadScenarios(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto scenario_filter = SanitizeId(request->scenario_id);
  for (const auto& task : catalog->tasks) {
    if (!scenario_filter.empty() && task.scenario_id != scenario_filter) {
      continue;
    }
    response->scenario_ids.push_back(task.scenario_id);
    response->task_ids.push_back(task.task_id);
    response->labels.push_back(task.label);
    response->task_types.push_back(task.task_type.empty() ? "station_transport" : task.task_type);
    response->pickup_station_ids.push_back(task.pickup_station_id);
    response->dropoff_station_ids.push_back(task.dropoff_station_id);
    response->station_sequences_csv.push_back(JoinIds(task.station_sequence_ids));
    response->required_capabilities.push_back(task.required_capability);
    response->resource_ids.push_back(task.resource_id);
    response->resource_types.push_back(task.resource_type);
    response->actions.push_back(task.action);
    response->hold_after_actions.push_back(task.hold_after_action);
    response->default_priorities.push_back(task.default_priority);
  }
  response->success = true;
  response->message =
      "loaded " + std::to_string(response->task_ids.size()) + " scenario task(s)";
}

void MissionRunnerNode::SubmitScenarioTask(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioTask::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioTask::Response>& response) {
  std::string message;
  const auto catalog = LoadScenarios(&message);
  const auto scenario_id = SanitizeId(request->scenario_id);
  const auto task_id = SanitizeId(request->task_id);
  const auto decision = robot_tasks::PlanScenarioTaskSubmit(
      robot_tasks::ScenarioTaskSubmitRequest{
          scenario_id, task_id, SanitizeId(request->order_id), request->priority,
          request->start_if_idle, request->preempt_current},
      catalog.has_value() ? &*catalog : nullptr,
      message);
  response->scenario_id = decision.scenario_id;
  response->task_id = decision.task_id;
  response->queue_size = static_cast<int>(mission_queue_.size());
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    return;
  }

  if (decision.dispatch_kind == robot_tasks::ScenarioTaskDispatchKind::kFacilityAction) {
    auto facility_request =
        std::make_shared<robot_interfaces_facility::srv::ExecuteFacilityAction::Request>();
    facility_request->request_id = decision.order_id;
    facility_request->resource_id = decision.resource_id;
    facility_request->resource_type = decision.resource_type;
    facility_request->action = decision.action;
    facility_request->priority = decision.priority;
    facility_request->start_if_idle = decision.start_if_idle;
    facility_request->preempt_current = decision.preempt_current;
    facility_request->hold_after_action = decision.hold_after_action;
    auto facility_response =
        std::make_shared<robot_interfaces_facility::srv::ExecuteFacilityAction::Response>();
    ExecuteFacilityAction(facility_request, facility_response);

    response->success = facility_response->success;
    response->mission_id = facility_response->mission_id;
    response->queue_size = facility_response->queue_size;
    response->message = facility_response->success
                            ? "queued scenario facility task " + decision.scenario_id + "/" +
                                  decision.task_id + ": " + facility_response->message
                            : "scenario facility task rejected by facility action chain: " +
                                  facility_response->message;
    return;
  }

  if (decision.dispatch_kind == robot_tasks::ScenarioTaskDispatchKind::kStationSequence) {
    auto sequence_request =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>();
    sequence_request->order_id = decision.order_id;
    sequence_request->station_ids = decision.station_ids;
    sequence_request->priority = decision.priority;
    sequence_request->start_if_idle = decision.start_if_idle;
    sequence_request->preempt_current = decision.preempt_current;
    auto sequence_response =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>();
    SubmitStationSequenceTask(sequence_request, sequence_response);

    response->success = sequence_response->success;
    response->mission_id =
        sequence_response->mission_ids.empty() ? "" : sequence_response->mission_ids.front();
    response->queue_size = sequence_response->queue_size;
    response->message = sequence_response->success
                            ? "queued scenario station sequence task " + decision.scenario_id +
                                  "/" + decision.task_id + ": " + sequence_response->message
                            : "scenario station sequence task rejected by sequence chain: " +
                                  sequence_response->message;
    return;
  }

  auto fleet_request =
      std::make_shared<robot_interfaces_fleet::srv::SubmitFleetStationTask::Request>();
  fleet_request->task_id = decision.order_id;
  fleet_request->required_capability = decision.required_capability;
  fleet_request->pickup_station = decision.pickup_station;
  fleet_request->dropoff_station = decision.dropoff_station;
  fleet_request->priority = decision.priority;
  fleet_request->start_if_idle = decision.start_if_idle;
  fleet_request->preempt_current = decision.preempt_current;
  auto fleet_response =
      std::make_shared<robot_interfaces_fleet::srv::SubmitFleetStationTask::Response>();
  SubmitFleetStationTask(fleet_request, fleet_response);

  response->success = fleet_response->success;
  response->mission_id = fleet_response->mission_id;
  response->assigned_robot_id = fleet_response->assigned_robot_id;
  response->queue_size = fleet_response->queue_size;
  response->message = fleet_response->success
                          ? "queued scenario task " + decision.scenario_id + "/" +
                                decision.task_id + ": " + fleet_response->message
                          : "scenario task rejected by fleet task chain: " +
                                fleet_response->message;
}

void MissionRunnerNode::ListScenarioWorkflows(
    const std::shared_ptr<robot_interfaces_business::srv::ListScenarioWorkflows::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ListScenarioWorkflows::Response>& response) {
  std::string message;
  const auto catalog = LoadScenarios(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto scenario_filter = SanitizeId(request->scenario_id);
  for (const auto& workflow : catalog->workflows) {
    if (!scenario_filter.empty() && workflow.scenario_id != scenario_filter) {
      continue;
    }
    response->scenario_ids.push_back(workflow.scenario_id);
    response->workflow_ids.push_back(workflow.workflow_id);
    response->labels.push_back(workflow.label);
    response->task_ids_csv.push_back(JoinIds(workflow.task_ids));
    response->default_priorities.push_back(workflow.default_priority);
  }
  response->success = true;
  response->message =
      "loaded " + std::to_string(response->workflow_ids.size()) + " scenario workflow(s)";
}

void MissionRunnerNode::SubmitScenarioWorkflow(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioWorkflow::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitScenarioWorkflow::Response>& response) {
  std::string message;
  const auto catalog = LoadScenarios(&message);
  const auto scenario_id = SanitizeId(request->scenario_id);
  const auto workflow_id = SanitizeId(request->workflow_id);
  const auto decision = robot_tasks::PlanScenarioWorkflowSubmit(
      robot_tasks::ScenarioWorkflowSubmitRequest{
          scenario_id, workflow_id, SanitizeId(request->order_id), request->priority,
          request->start_if_idle, request->preempt_current},
      catalog.has_value() ? &*catalog : nullptr,
      message);
  response->scenario_id = decision.scenario_id;
  response->workflow_id = decision.workflow_id;
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  struct ScopedWorkflowOrder {
    std::string& slot;
    std::string previous;
    ScopedWorkflowOrder(std::string& target, std::string value)
        : slot(target), previous(std::move(target)) {
      slot = std::move(value);
    }
    ~ScopedWorkflowOrder() { slot = std::move(previous); }
  };
  const ScopedWorkflowOrder workflow_scope(
      pending_workflow_order_id_, SanitizeId(request->order_id));

  for (std::size_t index = 0; index < decision.steps.size(); ++index) {
    const auto& step = decision.steps[index];
    auto task_request = std::make_shared<robot_interfaces_business::srv::SubmitScenarioTask::Request>();
    task_request->scenario_id = step.scenario_id;
    task_request->task_id = step.task_id;
    task_request->order_id = step.order_id;
    task_request->priority = step.priority;
    task_request->start_if_idle = step.start_if_idle;
    task_request->preempt_current = step.preempt_current;
    auto task_response =
        std::make_shared<robot_interfaces_business::srv::SubmitScenarioTask::Response>();
    SubmitScenarioTask(task_request, task_response);
    if (!task_response->success) {
      response->success = false;
      response->queued_count = static_cast<int>(response->mission_ids.size());
      response->queue_size = task_response->queue_size;
      response->message = "scenario workflow rejected at step " +
                          std::to_string(static_cast<int>(index) + 1) + ": " +
                          task_response->message;
      return;
    }
    response->mission_ids.push_back(task_response->mission_id);
    response->queue_size = task_response->queue_size;
  }
  response->success = true;
  response->queued_count = static_cast<int>(response->mission_ids.size());
  response->queue_size = static_cast<int>(mission_queue_.size());
  response->message = "queued scenario workflow " + decision.scenario_id + "/" +
                      decision.workflow_id +
                      " with " + std::to_string(response->queued_count) + " task(s)";
}

std::optional<robot_tasks::FacilityCatalog> MissionRunnerNode::LoadFacilities(std::string* message) const {
  const auto catalog = robot_tasks::LoadFacilityCatalog(facility_file_);
  if (!catalog.has_value()) {
    if (message != nullptr) {
      *message = "failed to load facility catalog: " + facility_file_;
    }
    return std::nullopt;
  }
  return catalog;
}

bool MissionRunnerNode::ResourceAvailable(const robot_tasks::FacilityResource& resource) const {
  return robot_tasks::FacilityResourceAvailable(resource, facility_reservations_);
}

std::string MissionRunnerNode::ResourceStatus(const robot_tasks::FacilityResource& resource) const {
  return robot_tasks::FacilityResourceStatus(resource, facility_reservations_);
}

void MissionRunnerNode::ListFacilityResources(
    const std::shared_ptr<robot_interfaces_facility::srv::ListFacilityResources::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ListFacilityResources::Response>& response) {
  std::string message;
  const auto catalog = LoadFacilities(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto projection = robot_tasks::BuildFacilityResourceListProjection(
      *catalog, facility_reservations_,
      robot_tasks::FacilityResourceListRequest{
          request->include_disabled, request->resource_type});
  response->success = projection.success;
  response->resource_ids = projection.resource_ids;
  response->resource_types = projection.resource_types;
  response->station_ids = projection.station_ids;
  response->enabled = projection.enabled;
  response->available = projection.available;
  response->holder_ids = projection.holder_ids;
  response->status = projection.status;
  response->message = projection.message;
}

void MissionRunnerNode::ReleaseResourcesForHolder(const std::string& holder_id) {
  robot_tasks::ReleaseResourcesForHolder(facility_reservations_, holder_id);
}

void MissionRunnerNode::ReserveFacilityResource(
    const std::shared_ptr<robot_interfaces_facility::srv::ReserveFacilityResource::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ReserveFacilityResource::Response>& response) {
  std::string message;
  const auto catalog = LoadFacilities(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto* resource = robot_tasks::FindFacilityResource(*catalog, request->resource_id);
  if (resource == nullptr) {
    response->success = false;
    response->message = "unknown facility resource: " + request->resource_id;
    return;
  }
  const auto holder_id =
      SanitizeId(request->holder_id.empty() ? request->resource_id : request->holder_id);
  const auto result = robot_tasks::ReserveFacilityResource(
      facility_reservations_, *resource, holder_id, SanitizeId(request->mission_id),
      request->release_existing_for_holder);
  response->success = result.success;
  response->resource_id = result.resource_id;
  response->holder_id = result.holder_id;
  response->status = result.status;
  response->message = result.message;
}

void MissionRunnerNode::ReleaseFacilityResource(
    const std::shared_ptr<robot_interfaces_facility::srv::ReleaseFacilityResource::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ReleaseFacilityResource::Response>& response) {
  const auto result = robot_tasks::ReleaseFacilityResource(
      facility_reservations_, request->resource_id, SanitizeId(request->holder_id));
  response->success = result.success;
  response->resource_id = result.resource_id;
  response->status = result.status;
  response->message = result.message;
}

const robot_tasks::FacilityResource* MissionRunnerNode::FindFacilityByType(
    const robot_tasks::FacilityCatalog& catalog, const std::string& resource_id,
    const std::string& resource_type, std::string* message) const {
  const auto* resource = robot_tasks::FindFacilityResource(catalog, resource_id);
  if (resource == nullptr) {
    if (message != nullptr) {
      *message = "unknown " + resource_type + " resource: " + resource_id;
    }
    return nullptr;
  }
  if (resource->type != resource_type) {
    if (message != nullptr) {
      *message = resource_id + " is not a " + resource_type;
    }
    return nullptr;
  }
  return resource;
}

template <typename ResponseT>
void MissionRunnerNode::FillLiftStateResponse(
    const robot_tasks::FacilityResource& resource,
    const std::shared_ptr<ResponseT>& response) const {
  const auto projection = robot_tasks::BuildFacilityResourceStateProjection(
      resource, facility_reservations_, "lift");
  response->success = true;
  response->lift_id = projection.resource_id;
  response->station_id = projection.station_id;
  response->available = projection.available;
  response->holder_id = projection.holder_id;
  response->status = projection.status;
  response->message = projection.message;
}

template <typename ResponseT>
void MissionRunnerNode::FillDoorStateResponse(
    const robot_tasks::FacilityResource& resource,
    const std::shared_ptr<ResponseT>& response) const {
  const auto projection = robot_tasks::BuildFacilityResourceStateProjection(
      resource, facility_reservations_, "door");
  response->success = true;
  response->door_id = projection.resource_id;
  response->station_id = projection.station_id;
  response->available = projection.available;
  response->holder_id = projection.holder_id;
  response->status = projection.status;
  response->message = projection.message;
}

void MissionRunnerNode::RequestLiftSession(
    const std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::RequestLiftSession::Response>& response) {
  std::string message;
  const auto catalog = LoadFacilities(&message);
  const auto lift_id = SanitizeId(request->lift_id);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    response->lift_id = lift_id;
    return;
  }
  const auto* lift = FindFacilityByType(*catalog, lift_id, "elevator", &message);
  if (lift == nullptr) {
    response->success = false;
    response->message = message;
    response->lift_id = lift_id;
    return;
  }
  const auto session_id =
      robot_tasks::BuildLiftSessionId(SanitizeId(request->session_id), lift->id);
  const auto holder_id =
      robot_tasks::BuildLiftSessionHolderId(SanitizeId(request->requester_id), session_id);
  const auto result = robot_tasks::ReserveLiftSessionResource(
      facility_reservations_, *lift, session_id, holder_id,
      request->release_existing_for_requester);
  response->success = result.success;
  response->session_id = result.session_id;
  response->lift_id = result.lift_id;
  response->status = result.status;
  response->message = result.message;
}

void MissionRunnerNode::ReleaseLiftSession(
    const std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ReleaseLiftSession::Response>& response) {
  const auto lift_id = SanitizeId(request->lift_id);
  const auto session_id = SanitizeId(request->session_id);
  response->lift_id = lift_id;
  response->session_id = session_id;
  const auto result =
      robot_tasks::ReleaseLiftSessionResource(facility_reservations_, lift_id, session_id);
  response->success = result.success;
  response->status = result.status;
  response->message = result.message;
}

void MissionRunnerNode::GetLiftState(
    const std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::GetLiftState::Response>& response) {
  std::string message;
  const auto catalog = LoadFacilities(&message);
  const auto lift_id = SanitizeId(request->lift_id);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    response->lift_id = lift_id;
    return;
  }
  const auto* lift = FindFacilityByType(*catalog, lift_id, "elevator", &message);
  if (lift == nullptr) {
    response->success = false;
    response->message = message;
    response->lift_id = lift_id;
    return;
  }
  FillLiftStateResponse(*lift, response);
}

void MissionRunnerNode::GetDoorState(
    const std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::GetDoorState::Response>& response) {
  std::string message;
  const auto catalog = LoadFacilities(&message);
  const auto door_id = SanitizeId(request->door_id);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    response->door_id = door_id;
    return;
  }
  const auto* door = FindFacilityByType(*catalog, door_id, "door", &message);
  if (door == nullptr) {
    response->success = false;
    response->message = message;
    response->door_id = door_id;
    return;
  }
  FillDoorStateResponse(*door, response);
}

std::optional<robot_tasks::DockCatalog> MissionRunnerNode::LoadDocks(std::string* message) const {
  const auto catalog = robot_tasks::LoadDockCatalog(dock_file_);
  if (!catalog.has_value()) {
    if (message != nullptr) {
      *message = "failed to load dock catalog: " + dock_file_;
    }
    return std::nullopt;
  }
  return catalog;
}

const robot_tasks::Dock* MissionRunnerNode::ResolveDock(
    const robot_tasks::DockCatalog& catalog, const std::string& requested_dock_id,
    std::string* message) const {
  if (!requested_dock_id.empty()) {
    const auto* dock = robot_tasks::FindDock(catalog, requested_dock_id);
    if (dock == nullptr && message != nullptr) {
      *message = "unknown dock: " + requested_dock_id;
    }
    return dock;
  }
  const auto* dock = robot_tasks::FindFirstEnabledDock(catalog);
  if (dock == nullptr && message != nullptr) {
    *message = "no enabled dock";
  }
  return dock;
}

void MissionRunnerNode::ListDocks(
    const std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::ListDocks::Response>& response) {
  std::string message;
  const auto catalog = LoadDocks(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto projection = robot_tasks::BuildDockListProjection(
      *catalog, dock_states_, facility_reservations_, request->include_disabled);
  response->dock_ids = projection.dock_ids;
  response->station_ids = projection.station_ids;
  response->approach_station_ids = projection.approach_station_ids;
  response->charger_resource_ids = projection.charger_resource_ids;
  response->enabled = projection.enabled;
  response->available = projection.available;
  response->states = projection.states;
  response->mission_ids = projection.mission_ids;
  response->success = true;
  response->message = projection.message;
}

void MissionRunnerNode::GetDockState(
    const std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::GetDockState::Response>& response) {
  std::string message;
  const auto catalog = LoadDocks(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto* dock = ResolveDock(*catalog, SanitizeId(request->dock_id), &message);
  if (dock == nullptr) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto projection = robot_tasks::BuildDockStateProjection(
      *dock, dock_states_, facility_reservations_);
  response->dock_id = projection.dock_id;
  response->station_id = projection.station_id;
  response->approach_station_id = projection.approach_station_id;
  response->charger_resource_id = projection.charger_resource_id;
  response->enabled = projection.enabled;
  response->available = projection.available;
  response->state = projection.state;
  response->mission_id = projection.mission_id;
  response->success = true;
  response->message = "dock " + dock->id + " state=" + response->state;
}

bool MissionRunnerNode::ValidateDockReferences(
    const robot_tasks::Dock& dock, const robot_tasks::FacilityCatalog& facilities,
    const robot_tasks::StationCatalog& stations, std::string* message) const {
  const auto* charger = robot_tasks::FindFacilityResource(facilities, dock.charger_resource_id);
  if (charger == nullptr || charger->type != "charger") {
    if (message != nullptr) {
      *message = "dock charger resource not found or not charger: " + dock.charger_resource_id;
    }
    return false;
  }
  if (robot_tasks::FindStation(stations, dock.approach_station_id) == nullptr) {
    if (message != nullptr) {
      *message = "dock approach station not found: " + dock.approach_station_id;
    }
    return false;
  }
  return true;
}

void MissionRunnerNode::RequestDocking(
    const std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::RequestDocking::Response>& response) {
  std::string message;
  const auto docks = LoadDocks(&message);
  const auto facilities = LoadFacilities(&message);
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!docks.has_value() || !facilities.has_value() || !stations.has_value()) {
    response->success = false;
    response->message = docks.has_value() && facilities.has_value()
                            ? "failed to load station catalog: " + context_.station_file
                            : message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto* dock = ResolveDock(*docks, SanitizeId(request->dock_id), &message);
  if (dock == nullptr) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->dock_id = dock->id;
  const auto dock_projection = robot_tasks::BuildDockStateProjection(
      *dock, dock_states_, facility_reservations_);
  const bool dock_references_valid = ValidateDockReferences(*dock, *facilities, *stations, &message);
  const auto dock_gate = robot_tasks::PlanDockingRequestGate(
      robot_tasks::DockingRequestGateRequest{
          dock->id, dock_projection.enabled, dock_projection.available, dock_projection.state,
          dock_references_valid, message});
  if (!dock_gate.accepted) {
    response->success = false;
    response->state = dock_gate.state;
    response->message = dock_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto previous_order_sequence = next_docking_request_sequence_;
  const auto request_id = SanitizeId(request->request_id);
  const std::string mission_id =
      request_id.empty() ? "docking_request_" + dock->id + "_" +
                               std::to_string(next_docking_request_sequence_++)
                         : "docking_request_" + request_id;
  if (MissionIdActiveOrQueued(mission_id)) {
    const auto duplicate_gate = robot_tasks::PlanDockingRequestGate(
        robot_tasks::DockingRequestGateRequest{
            dock->id, true, true, dock_projection.state, true, "", mission_id, true});
    response->success = false;
    response->mission_id = duplicate_gate.mission_id;
    response->state = duplicate_gate.state;
    response->message = duplicate_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto* approach_station = robot_tasks::FindStation(*stations, dock->approach_station_id);
  auto profile = robot_tasks::BuildStationWaypointProfile(mission_id, *approach_station);
  const auto preflight = ValidateMissionForQueue(profile);
  const auto preflight_gate = robot_tasks::PlanDockingRequestGate(
      robot_tasks::DockingRequestGateRequest{
          dock->id, true, true, dock_projection.state, true, "", mission_id, false, preflight});
  if (!preflight_gate.accepted) {
    response->success = false;
    response->mission_id = preflight_gate.mission_id;
    response->state = preflight_gate.state;
    response->message = preflight_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  auto previous_facility_reservations_ = facility_reservations_;
  auto previous_facility_resource_by_mission_ = facility_resource_by_mission_;
  auto previous_dock_states_ = dock_states_;
  auto previous_dock_by_mission_ = dock_by_mission_;
  facility_reservations_[dock->charger_resource_id] =
      robot_tasks::ResourceReservation{mission_id, mission_id, "APPROACHING", true};
  facility_resource_by_mission_[mission_id] = dock->charger_resource_id;
  dock_states_[dock->id] =
      DockRuntimeState{dock->id, mission_id, "APPROACHING", request->simulate_contact_success, 0};
  dock_by_mission_[mission_id] = dock->id;
  const auto admission = AdmitQueuedMission(
      QueuedMission{profile, "docking:" + dock->id, request->priority,
                    0},
      request->start_if_idle, request->preempt_current,
      "preempting active mission for docking " + mission_id,
      "queued docking request " + mission_id + " for dock " + dock->id);
  if (!admission.success) {
    facility_reservations_.swap(previous_facility_reservations_);
    facility_resource_by_mission_.swap(previous_facility_resource_by_mission_);
    dock_states_.swap(previous_dock_states_);
    dock_by_mission_.swap(previous_dock_by_mission_);
    next_docking_request_sequence_ = previous_order_sequence;
  }
  response->success = admission.success;
  response->mission_id = mission_id;
  response->state = admission.success ? "APPROACHING" : dock_projection.state;
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::RequestUndocking(
    const std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::RequestUndocking::Response>& response) {
  std::string message;
  const auto catalog = LoadDocks(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto* dock = ResolveDock(*catalog, SanitizeId(request->dock_id), &message);
  if (dock == nullptr) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto decision = robot_tasks::PlanUndocking(
      robot_tasks::UndockingRequest{
          dock->id, dock->charger_resource_id, SanitizeId(request->request_id),
          request->release_charger},
      dock_states_, facility_reservations_);
  robot_tasks::ApplyUndockingDecision(
      decision, dock->charger_resource_id, dock_states_, facility_reservations_,
      facility_resource_by_mission_);
  RecordMissionEventFor(
      decision.mission_id, decision.state, decision.previous_state, decision.message, true);
  response->success = decision.success;
  response->dock_id = dock->id;
  response->state = decision.state;
  response->message = decision.message;
}

robot_tasks::PayloadWorkflowState MissionRunnerNode::CurrentPayloadWorkflowState() const {
  robot_tasks::PayloadWorkflowState state;
  state.loaded = payload_loaded_;
  state.payload_id = payload_id_;
  state.state = payload_state_;
  state.last_action = payload_last_action_;
  state.message = payload_message_;
  state.weight_kg = payload_weight_kg_;
  state.capacity_kg = payload_capacity_kg_;
  state.top_module_type = top_module_type_;
  return state;
}

void MissionRunnerNode::ApplyPayloadWorkflowDecision(
    const robot_tasks::PayloadWorkflowDecision& decision) {
  if (!decision.mutate_state) {
    return;
  }
  payload_loaded_ = decision.loaded;
  payload_id_ = decision.payload_id;
  payload_weight_kg_ = decision.weight_kg;
  payload_state_ = decision.state;
  payload_last_action_ = decision.last_action;
  payload_message_ = decision.message;
}

void MissionRunnerNode::RecordPayloadWorkflowEvent(
    const robot_tasks::PayloadWorkflowDecision& decision) {
  if (decision.event_mission_id.empty()) {
    return;
  }
  RecordMissionEventFor(
      decision.event_mission_id, decision.event_state,
      decision.event_previous_state, decision.event_message,
      decision.event_recoverable);
}

void MissionRunnerNode::ConfirmLoad(
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmLoad::Response>& response) {
  const auto requested_payload_id = SanitizeId(request->payload_id);
  const auto station_id = SanitizeId(request->station_id);

  auto* transport = FindActiveStationTransport();
  if (transport != nullptr) {
    if (paused_.paused()) {
      response->success = false;
      response->message =
          "station transport is paused; resume it before confirming load";
      response->payload_id = payload_id_;
      response->state = payload_state_;
      response->loaded = payload_loaded_;
      response->weight_kg = payload_weight_kg_;
      return;
    }
    const auto transport_decision = robot_tasks::PlanStationTransportConfirmLoad(
        transport->state, station_id, requested_payload_id);
    if (!transport_decision.accepted) {
      PublishPayloadState();
      response->success = false;
      response->message = transport_decision.message;
      response->payload_id = payload_id_;
      response->state = payload_state_;
      response->loaded = payload_loaded_;
      response->weight_kg = payload_weight_kg_;
      return;
    }

    const auto payload_decision = robot_tasks::PlanConfirmLoad(
        CurrentPayloadWorkflowState(), requested_payload_id, station_id,
        request->weight_kg);
    if (!payload_decision.success) {
      PublishPayloadState();
      response->success = false;
      response->message = payload_decision.message;
      response->payload_id = payload_decision.payload_id;
      response->state = payload_decision.state;
      response->loaded = payload_decision.loaded;
      response->weight_kg = payload_decision.weight_kg;
      return;
    }

    ApplyPayloadWorkflowDecision(payload_decision);
    RecordPayloadWorkflowEvent(payload_decision);
    transport->state = transport_decision.next_state;
    PublishPayloadState();

    std::string dispatch_message;
    const bool dispatched = DispatchStationTransportLeg(
        transport->state.mission_id, robot_tasks::StationTransportLeg::kDropoff,
        &dispatch_message);
    response->success = dispatched;
    response->message =
        payload_decision.message + "; " +
        (dispatched ? dispatch_message : "dropoff dispatch failed: " + dispatch_message);
    response->payload_id = payload_id_;
    response->state = payload_state_;
    response->loaded = payload_loaded_;
    response->weight_kg = payload_weight_kg_;
    return;
  }

  const auto payload_id = requested_payload_id.empty() ? "payload" : requested_payload_id;
  const auto decision = robot_tasks::PlanConfirmLoad(
      CurrentPayloadWorkflowState(), payload_id, station_id, request->weight_kg);
  if (!decision.success) {
    PublishPayloadState();
    response->success = false;
    response->message = decision.message;
    response->payload_id = decision.payload_id;
    response->state = decision.state;
    response->loaded = decision.loaded;
    response->weight_kg = decision.weight_kg;
    return;
  }
  ApplyPayloadWorkflowDecision(decision);
  RecordPayloadWorkflowEvent(decision);
  PublishPayloadState();
  response->success = true;
  response->message = decision.message;
  response->payload_id = decision.payload_id;
  response->state = decision.state;
  response->loaded = decision.loaded;
  response->weight_kg = decision.weight_kg;
}

void MissionRunnerNode::ConfirmUnload(
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmUnload::Response>& response) {
  const auto requested_payload_id = SanitizeId(request->payload_id);
  const auto station_id = SanitizeId(request->station_id);

  auto* transport = FindActiveStationTransport();
  if (transport != nullptr) {
    if (paused_.paused()) {
      response->success = false;
      response->message =
          "station transport is paused; resume it before confirming unload";
      response->payload_id = payload_id_;
      response->state = payload_state_;
      response->loaded = payload_loaded_;
      return;
    }
    const auto transport_decision = robot_tasks::PlanStationTransportConfirmUnload(
        transport->state, station_id, requested_payload_id);
    if (!transport_decision.accepted) {
      response->success = false;
      response->message = transport_decision.message;
      response->payload_id = payload_id_;
      response->state = payload_state_;
      response->loaded = payload_loaded_;
      return;
    }

    const auto payload_decision = robot_tasks::PlanConfirmUnload(
        CurrentPayloadWorkflowState(), requested_payload_id, station_id);
    if (!payload_decision.success) {
      response->success = false;
      response->message = payload_decision.message;
      response->payload_id = payload_decision.payload_id;
      response->state = payload_decision.state;
      response->loaded = payload_decision.loaded;
      return;
    }

    const std::string completed_mission_id = transport->state.mission_id;
    ApplyPayloadWorkflowDecision(payload_decision);
    RecordPayloadWorkflowEvent(payload_decision);
    transport->state = transport_decision.next_state;
    PublishPayloadState();
    CompleteStationTransportSuccess(completed_mission_id, transport_decision.message);

    response->success = true;
    response->message = payload_decision.message + "; station transport completed";
    response->payload_id = requested_payload_id;
    response->state = payload_state_;
    response->loaded = payload_loaded_;
    return;
  }

  const auto decision = robot_tasks::PlanConfirmUnload(
      CurrentPayloadWorkflowState(), requested_payload_id, station_id);
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    response->payload_id = decision.payload_id;
    response->state = decision.state;
    response->loaded = decision.loaded;
    return;
  }
  const auto response_payload_id =
      decision.mutate_state && !decision.event_mission_id.empty()
          ? decision.event_mission_id.substr(std::string("payload_").size())
          : decision.payload_id;
  ApplyPayloadWorkflowDecision(decision);
  RecordPayloadWorkflowEvent(decision);
  PublishPayloadState();
  RequestPendingStationTransportStartAfterPayloadCleared();
  response->success = true;
  response->message = decision.message;
  response->payload_id = response_payload_id;
  response->state = decision.state;
  response->loaded = decision.loaded;
}

void MissionRunnerNode::SetPayloadLoaded(
    const std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::SetPayloadLoaded::Response>& response) {
  auto* transport = FindActiveStationTransport();
  if (transport != nullptr &&
      transport->state.phase == robot_tasks::StationTransportPhase::kNeedsOperator &&
      !request->loaded) {
    const auto decision = robot_tasks::PlanSetPayloadLoaded(
        CurrentPayloadWorkflowState(), false, "", 0.0, request->message);
    if (!decision.success) {
      response->success = false;
      response->message = decision.message;
      response->payload_id = decision.payload_id;
      response->state = decision.state;
      response->loaded = decision.loaded;
      response->weight_kg = decision.weight_kg;
      return;
    }

    const std::string mission_id = transport->state.mission_id;
    ApplyPayloadWorkflowDecision(decision);
    RecordPayloadWorkflowEvent(decision);
    transport->state.payload_loaded = false;
    transport->state.payload_id.clear();
    transport->state.phase = robot_tasks::StationTransportPhase::kCanceled;
    PublishPayloadState();
    ReleaseAllResourcesForMission(mission_id);
    FinishStationTransportTerminal(
        mission_id, "CANCELED",
        "operator cleared payload after station transport failure", false);

    response->success = true;
    response->message = "payload cleared and failed station transport canceled";
    response->payload_id = payload_id_;
    response->state = payload_state_;
    response->loaded = payload_loaded_;
    response->weight_kg = payload_weight_kg_;
    return;
  }

  if (transport != nullptr ||
      (request->loaded && HasPendingStationTransport())) {
    response->success = false;
    response->message =
        "set_payload_loaded cannot bypass an active or queued station transport";
    response->payload_id = payload_id_;
    response->state = payload_state_;
    response->loaded = payload_loaded_;
    response->weight_kg = payload_weight_kg_;
    return;
  }
  const auto payload_id = SanitizeId(request->payload_id.empty() ? "payload" : request->payload_id);
  const auto decision = robot_tasks::PlanSetPayloadLoaded(
      CurrentPayloadWorkflowState(), request->loaded, payload_id,
      request->weight_kg, request->message);
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    response->payload_id = decision.payload_id;
    response->state = decision.state;
    response->loaded = decision.loaded;
    response->weight_kg = decision.weight_kg;
    return;
  }
  ApplyPayloadWorkflowDecision(decision);
  RecordPayloadWorkflowEvent(decision);
  PublishPayloadState();
  RequestPendingStationTransportStartAfterPayloadCleared();
  response->success = true;
  response->message = decision.message;
  response->payload_id = decision.payload_id;
  response->state = decision.state;
  response->loaded = decision.loaded;
  response->weight_kg = decision.weight_kg;
}

void MissionRunnerNode::ExecuteTopModuleAction(
    const std::shared_ptr<robot_interfaces_facility::srv::ExecuteTopModuleAction::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ExecuteTopModuleAction::Response>& response) {
  const auto action = SanitizeId(request->action.empty() ? "inspect" : request->action);
  const auto decision =
      robot_tasks::PlanTopModuleAction(CurrentPayloadWorkflowState(), action);
  if (!decision.success) {
    response->success = false;
    response->action = action;
    response->state = decision.state;
    response->loaded = decision.loaded;
    response->payload_id = decision.payload_id;
    response->message = decision.message;
    return;
  }
  ApplyPayloadWorkflowDecision(decision);
  RecordPayloadWorkflowEvent(decision);
  PublishPayloadState();
  response->success = true;
  response->message = decision.message;
  response->action = action;
  response->state = decision.state;
  response->loaded = decision.loaded;
  response->payload_id = decision.payload_id;
}

robot_tasks::MissionLocalizationState MissionRunnerNode::CurrentLocalizationState() const {
  robot_tasks::MissionLocalizationState state;
  state.localized = localization_localized_;
  state.state = localization_state_;
  state.station_id = localization_station_id_;
  state.message = localization_message_;
  state.covariance_xy = localization_covariance_xy_;
  state.paused_mission = localization_paused_mission_;
  return state;
}

void MissionRunnerNode::ApplyLocalizationDecision(
    const robot_tasks::MissionLocalizationDecision& decision) {
  localization_localized_ = decision.localization.localized;
  localization_state_ = decision.localization.state;
  localization_station_id_ = decision.localization.station_id;
  localization_message_ = decision.localization.message;
  localization_covariance_xy_ = decision.localization.covariance_xy;
  localization_paused_mission_ = decision.localization.paused_mission;

  if (decision.event.emit) {
    RecordMissionEventFor(
        decision.event.mission_id, decision.event.state, decision.event.previous_state,
        decision.event.message, decision.event.recoverable);
  }
  if (decision.side_effects.request_pause) {
    paused_.Set(robot_tasks::PauseSource::kLocalization, true);
    if (mission_active_) {
      UpdateSequencePause(true);
    }
  }
  if (decision.side_effects.request_resume) {
    paused_.Set(robot_tasks::PauseSource::kLocalization, false);
    if (mission_active_) {
      UpdateSequencePause(paused_.RunnerPaused());
    }
  }
  if (decision.side_effects.set_runner_state &&
      !(decision.side_effects.request_resume && paused_.paused())) {
    SetState(
        decision.side_effects.request_resume ? ResumeDisplayState()
                                             : decision.side_effects.runner_state,
        decision.side_effects.runner_message, decision.side_effects.runner_recoverable);
  }
}

void MissionRunnerNode::HandleLocalizationPose(const geometry_msgs::msg::PoseWithCovarianceStamped& pose) {
  const auto decision = robot_tasks::PlanLocalizationPoseUpdate(
      robot_tasks::MissionLocalizationPoseUpdateRequest{
          CurrentLocalizationState(), pose.pose.covariance[0], pose.pose.covariance[7],
          localization_covariance_threshold_, localization_pause_on_lost_, RunnerBusy(),
          paused_.Has(robot_tasks::PauseSource::kLocalization)});
  ApplyLocalizationDecision(decision);
  PublishLocalizationHealth();
}

void MissionRunnerNode::RequestRelocalization(
    const std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::RequestRelocalization::Response>& response) {
  const auto decision = robot_tasks::PlanRelocalizationRequest(
      robot_tasks::MissionRelocalizationRequest{CurrentLocalizationState(), request->reason});
  ApplyLocalizationDecision(decision);
  PublishLocalizationHealth();
  response->success = true;
  response->message = localization_message_;
  response->state = localization_state_;
  response->localized = localization_localized_;
}

void MissionRunnerNode::SetInitialPoseFromStation(
    const std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::SetInitialPoseFromStation::Response>& response) {
  const auto station_id = SanitizeId(request->station_id);
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!stations.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    response->station_id = station_id;
    response->state = localization_state_;
    response->localized = localization_localized_;
    return;
  }
  const auto* station = robot_tasks::FindStation(*stations, station_id);
  if (station == nullptr) {
    response->success = false;
    response->message = "unknown station: " + station_id;
    response->station_id = station_id;
    response->state = localization_state_;
    response->localized = localization_localized_;
    return;
  }
  geometry_msgs::msg::PoseWithCovarianceStamped pose;
  pose.header.stamp = now();
  pose.header.frame_id = station->frame_id.empty() ? "map" : station->frame_id;
  pose.pose.pose.position.x = station->x;
  pose.pose.pose.position.y = station->y;
  pose.pose.pose.orientation = QuaternionFromYaw(station->yaw);
  pose.pose.covariance[0] = 0.05;
  pose.pose.covariance[7] = 0.05;
  pose.pose.covariance[35] = 0.05;
  initial_pose_pub_->publish(pose);
  const auto decision = robot_tasks::PlanInitialPoseRecovery(
      robot_tasks::MissionInitialPoseRecoveryRequest{
          CurrentLocalizationState(), station->id, RunnerBusy(), paused_.paused(), 0.05});
  ApplyLocalizationDecision(decision);
  PublishLocalizationHealth();
  response->success = true;
  response->message = localization_message_;
  response->station_id = station->id;
  response->state = localization_state_;
  response->localized = localization_localized_;
}

robot_tasks::MissionSafetyState MissionRunnerNode::CurrentMissionSafetyState() const {
  robot_tasks::MissionSafetyState state;
  state.obstacle_blocked = safety_obstacle_blocked_;
  state.blockage_paused_mission = safety_blockage_paused_mission_;
  state.runtime_speed_limit_mps = safety_runtime_speed_limit_mps_;
  state.zone_speed_limit_mps = safety_zone_speed_limit_mps_;
  state.stop_reason = safety_stop_reason_;
  state.blockage_id = safety_blockage_id_;
  state.mission_id = safety_mission_id_;
  state.message = safety_message_;
  return state;
}

double MissionRunnerNode::EffectiveSafetySpeedLimit() const {
  return robot_tasks::EffectiveSafetySpeedLimit(CurrentMissionSafetyState());
}

std::string MissionRunnerNode::SafetyStateName() const {
  return robot_tasks::MissionSafetyStateName(CurrentMissionSafetyState());
}

void MissionRunnerNode::ApplyMissionSafetyDecision(
    const robot_tasks::MissionSafetyDecision& decision) {
  if (decision.mutate_state) {
    safety_obstacle_blocked_ = decision.safety.obstacle_blocked;
    safety_blockage_paused_mission_ = decision.safety.blockage_paused_mission;
    safety_runtime_speed_limit_mps_ = decision.safety.runtime_speed_limit_mps;
    safety_zone_speed_limit_mps_ = decision.safety.zone_speed_limit_mps;
    safety_stop_reason_ = decision.safety.stop_reason;
    safety_blockage_id_ = decision.safety.blockage_id;
    safety_mission_id_ = decision.safety.mission_id;
    safety_message_ = decision.safety.message;
  }
  if (decision.event.emit) {
    RecordMissionEventFor(
        decision.event.mission_id, decision.event.state, decision.event.previous_state,
        decision.event.message, decision.event.recoverable);
  }
  if (decision.side_effects.request_pause) {
    paused_.Set(robot_tasks::PauseSource::kObstacle, true);
    if (mission_active_) {
      UpdateSequencePause(true);
    }
  }
  if (decision.side_effects.request_resume) {
    paused_.Set(robot_tasks::PauseSource::kObstacle, false);
    if (mission_active_) {
      UpdateSequencePause(paused_.RunnerPaused());
    }
  }
  if (decision.side_effects.set_runner_state &&
      !(decision.side_effects.request_resume && paused_.paused())) {
    SetState(
        decision.side_effects.request_resume ? ResumeDisplayState()
                                             : decision.side_effects.runner_state,
        decision.side_effects.runner_message, decision.side_effects.runner_recoverable);
  }
}

void MissionRunnerNode::SetDynamicSpeedLimit(
    const std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::SetDynamicSpeedLimit::Response>& response) {
  const auto decision = robot_tasks::PlanSetDynamicSpeedLimit(
      robot_tasks::MissionSafetySpeedLimitRequest{
          CurrentMissionSafetyState(), request->speed_limit_mps, request->reason});
  ApplyMissionSafetyDecision(decision);
  if (decision.mutate_state) {
    PublishSafetyState();
  }

  response->success = decision.success;
  response->message = decision.response_message;
  response->runtime_speed_limit_mps = decision.response_runtime_speed_limit_mps;
  response->effective_speed_limit_mps = decision.response_effective_speed_limit_mps;
}

void MissionRunnerNode::ReportObstacleBlockage(
    const std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::ReportObstacleBlockage::Response>& response) {
  const auto blockage_id = SanitizeId(request->blockage_id.empty() ? "obstacle" : request->blockage_id);
  const auto decision = robot_tasks::PlanReportObstacleBlockage(
      robot_tasks::MissionSafetyReportBlockageRequest{
          CurrentMissionSafetyState(), blockage_id, request->reason,
          profile_.has_value() ? profile_->mission_id : "", previous_state_,
          request->pause_active, safety_obstacle_pause_on_blockage_, RunnerBusy(),
          paused_.Has(robot_tasks::PauseSource::kObstacle)});
  ApplyMissionSafetyDecision(decision);
  if (decision.mutate_state) {
    PublishSafetyState();
  }

  response->success = decision.success;
  response->message = decision.response_message;
  response->state = decision.response_state;
  response->blockage_id = decision.response_blockage_id;
}

void MissionRunnerNode::ClearObstacleBlockage(
    const std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Request>& request, const std::shared_ptr<robot_interfaces_navigation::srv::ClearObstacleBlockage::Response>& response) {
  const auto decision = robot_tasks::PlanClearObstacleBlockage(
      robot_tasks::MissionSafetyClearBlockageRequest{
          CurrentMissionSafetyState(), SanitizeId(request->blockage_id),
          request->resolution, current_state_, request->resume_active, RunnerBusy(),
          paused_.paused()});
  if (decision.success && !request->resume_active &&
      paused_.Has(robot_tasks::PauseSource::kObstacle)) {
    paused_.Set(robot_tasks::PauseSource::kOperator, true);
    paused_.Set(robot_tasks::PauseSource::kObstacle, false);
  }
  ApplyMissionSafetyDecision(decision);
  if (decision.mutate_state) {
    PublishSafetyState();
  }

  response->success = decision.success;
  response->message = decision.response_message;
  response->state = decision.response_state;
}

void MissionRunnerNode::ExecuteFacilityAction(
    const std::shared_ptr<robot_interfaces_facility::srv::ExecuteFacilityAction::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ExecuteFacilityAction::Response>& response) {
  std::string message;
  const auto facilities = LoadFacilities(&message);
  if (!facilities.has_value()) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto requested_resource_id = SanitizeId(request->resource_id);
  const auto requested_resource_type = SanitizeId(request->resource_type);
  const auto action = SanitizeId(request->action.empty() ? "use" : request->action);
  const auto selection = robot_tasks::SelectFacilityActionResource(
      *facilities, facility_reservations_, requested_resource_id, requested_resource_type);
  const auto* resource = selection.resource;
  if (resource == nullptr) {
    response->success = false;
    response->message = selection.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->resource_id = resource->id;
  response->action = action;
  if (!robot_tasks::FacilityActionSupported(resource->type, action)) {
    response->success = false;
    response->status = "rejected";
    response->message = "unsupported facility action " + action + " for " + resource->type;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!stations.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto* station = robot_tasks::FindStation(*stations, resource->station_id);
  if (station == nullptr) {
    response->success = false;
    response->message = "facility station not found: " + resource->station_id;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto request_id = SanitizeId(request->request_id);
  const auto mission_id =
      robot_tasks::BuildFacilityActionMissionId(request_id, resource->id, action);
  const auto duplicate_gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          mission_id, "facility action", "facility action",
          MissionIdActiveOrQueued(mission_id)});
  if (!duplicate_gate.accepted) {
    response->success = false;
    response->mission_id = duplicate_gate.mission_id;
    response->status = "duplicate";
    response->message = duplicate_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  auto profile = robot_tasks::BuildStationWaypointProfile(mission_id, *station);
  const auto preflight = ValidateMissionForQueue(profile);
  const auto gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          mission_id, "facility action", "facility action", false, preflight});
  if (!gate.accepted) {
    response->success = false;
    response->mission_id = gate.mission_id;
    response->status = "rejected";
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  auto previous_facility_reservations_ = facility_reservations_;
  auto previous_facility_resource_by_mission_ = facility_resource_by_mission_;
  robot_tasks::ReserveFacilityActionResource(
      facility_reservations_, facility_resource_by_mission_, *resource, mission_id,
      request->hold_after_action);
  const auto admission = AdmitQueuedMission(
      QueuedMission{
          profile, "facility_action:" + resource->id + ":" + action, request->priority,
          0},
      request->start_if_idle, request->preempt_current,
      "preempting active mission for facility action " + mission_id,
      "queued facility action " + action + " for " + resource->id + " at " + station->id);
  if (!admission.success) {
    facility_reservations_.swap(previous_facility_reservations_);
    facility_resource_by_mission_.swap(previous_facility_resource_by_mission_);
  }
  response->success = admission.success;
  response->mission_id = mission_id;
  response->status = admission.success ? "reserved" : "rejected";
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

std::vector<std::string> MissionRunnerNode::ReservedResourceIds() const {
  return robot_tasks::ReservedResourceIds(facility_reservations_);
}

const robot_tasks::FacilityResource* MissionRunnerNode::SelectChargingResource(
    const robot_tasks::FacilityCatalog& catalog, const std::string& requested_charger_id,
    std::string* message) const {
  if (!requested_charger_id.empty()) {
    const auto* resource = robot_tasks::FindFacilityResource(catalog, requested_charger_id);
    if (resource == nullptr) {
      if (message != nullptr) {
        *message = "unknown charger resource: " + requested_charger_id;
      }
      return nullptr;
    }
    if (resource->type != "charger") {
      if (message != nullptr) {
        *message = "facility resource is not a charger: " + requested_charger_id;
      }
      return nullptr;
    }
    if (!ResourceAvailable(*resource)) {
      if (message != nullptr) {
        *message = "charger unavailable: " + requested_charger_id;
      }
      return nullptr;
    }
    return resource;
  }
  const auto* resource =
      robot_tasks::FindFirstAvailableResource(catalog, "charger", ReservedResourceIds());
  if (resource == nullptr && message != nullptr) {
    *message = "no available charger resource";
  }
  return resource;
}

void MissionRunnerNode::RequestCharging(
    const std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::RequestCharging::Response>& response) {
  std::string message;
  const auto facilities = LoadFacilities(&message);
  if (!facilities.has_value()) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto* charger = SelectChargingResource(*facilities, request->charger_id, &message);
  if (charger == nullptr) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!stations.has_value()) {
    const auto gate = robot_tasks::PlanChargingRequestGate(
        robot_tasks::ChargingRequestGateRequest{
            "", charger->id, charger->station_id, false,
            "failed to load station catalog: " + context_.station_file});
    response->success = false;
    response->charger_id = gate.charger_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto* station = robot_tasks::FindStation(*stations, charger->station_id);
  if (station == nullptr) {
    const auto gate = robot_tasks::PlanChargingRequestGate(
        robot_tasks::ChargingRequestGateRequest{
            "", charger->id, charger->station_id, true, "", false});
    response->success = false;
    response->charger_id = gate.charger_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto previous_order_sequence = next_charging_request_sequence_;
  const auto sanitized_request_id = SanitizeId(request->request_id);
  const std::string mission_id =
      sanitized_request_id.empty()
          ? "charging_request_" + std::to_string(next_charging_request_sequence_++)
          : "charging_request_" + sanitized_request_id;
  if (MissionIdActiveOrQueued(mission_id)) {
    const auto gate = robot_tasks::PlanChargingRequestGate(
        robot_tasks::ChargingRequestGateRequest{
            mission_id, charger->id, charger->station_id, true, "", true, true});
    response->success = false;
    response->mission_id = gate.mission_id;
    response->charger_id = gate.charger_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  auto profile = robot_tasks::BuildStationWaypointProfile(mission_id, *station);
  const auto preflight = ValidateMissionForQueue(profile);
  const auto gate = robot_tasks::PlanChargingRequestGate(
      robot_tasks::ChargingRequestGateRequest{
          mission_id, charger->id, charger->station_id, true, "", true, false, preflight});
  if (!gate.accepted) {
    response->success = false;
    response->mission_id = gate.mission_id;
    response->charger_id = gate.charger_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  auto previous_facility_reservations_ = facility_reservations_;
  auto previous_facility_resource_by_mission_ = facility_resource_by_mission_;
  facility_reservations_[charger->id] =
      robot_tasks::ResourceReservation{mission_id, mission_id, "reserved"};
  facility_resource_by_mission_[mission_id] = charger->id;
  const auto admission = AdmitQueuedMission(
      QueuedMission{profile, "charging_request:" + mission_id, request->priority,
                    0},
      request->start_if_idle, request->preempt_current,
      "preempting active mission for charging request " + mission_id,
      "queued charging request " + mission_id + " using charger " + charger->id);
  if (!admission.success) {
    facility_reservations_.swap(previous_facility_reservations_);
    facility_resource_by_mission_.swap(previous_facility_resource_by_mission_);
    next_charging_request_sequence_ = previous_order_sequence;
  }
  response->success = admission.success;
  response->mission_id = mission_id;
  response->charger_id = charger->id;
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::RequestOpportunityCharging(
    const std::shared_ptr<robot_interfaces_mission::srv::RequestOpportunityCharging::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::RequestOpportunityCharging::Response>& response) {
  robot_tasks::OpportunityChargingPlanRequest plan_request;
  plan_request.requested_battery_voltage = request->battery_voltage;
  plan_request.current_battery_voltage = current_battery_voltage_;
  plan_request.requested_opportunity_threshold_voltage =
      request->opportunity_threshold_voltage;
  plan_request.default_opportunity_threshold_voltage = opportunity_charge_threshold_voltage_;
  plan_request.requested_critical_threshold_voltage = request->critical_threshold_voltage;
  plan_request.default_critical_threshold_voltage = critical_charge_threshold_voltage_;
  plan_request.requested_require_idle_queue = request->require_idle_queue;
  plan_request.default_require_idle_queue = opportunity_charge_require_idle_queue_;
  plan_request.mission_active = RunnerBusy();
  plan_request.queue_empty = mission_queue_.empty();
  plan_request.requested_priority = request->priority;
  plan_request.default_priority = opportunity_charge_priority_;
  plan_request.requested_preempt_current = request->preempt_current;
  const auto decision = robot_tasks::PlanOpportunityCharging(plan_request);

  response->evaluated_battery_voltage = decision.evaluated_battery_voltage;
  response->queue_size = static_cast<int>(mission_queue_.size());
  if (!decision.success || !decision.queue_charging) {
    response->success = decision.success;
    response->charging_queued = false;
    response->message = decision.message;
    return;
  }

  auto charging_request =
      std::make_shared<robot_interfaces_mission::srv::RequestCharging::Request>();
  charging_request->request_id = request->request_id;
  charging_request->charger_id = request->charger_id;
  charging_request->priority = decision.priority;
  charging_request->start_if_idle = request->start_if_idle;
  charging_request->preempt_current = decision.preempt_current;

  auto charging_response =
      std::make_shared<robot_interfaces_mission::srv::RequestCharging::Response>();
  RequestCharging(charging_request, charging_response);
  response->success = charging_response->success;
  response->charging_queued = charging_response->success;
  response->message = decision.queued_message_prefix + charging_response->message;
  response->mission_id = charging_response->mission_id;
  response->charger_id = charging_response->charger_id;
  response->queue_size = charging_response->queue_size;
}

std::optional<robot_tasks::MissionProfile> MissionRunnerNode::LoadDockProfile(std::string* message) const {
  const auto profile = robot_tasks::LoadMissionProfile(dock_mission_file_);
  if (!profile.has_value()) {
    if (message != nullptr) {
      *message = "failed to load dock mission profile: " + dock_mission_file_;
    }
    return std::nullopt;
  }
  if (message != nullptr) {
    *message = "loaded dock mission " + profile->mission_id;
  }
  return profile;
}

bool MissionRunnerNode::DockAlreadyRequestedOrRunning(const std::string& dock_mission_id) const {
  if (RunnerBusy() && ActiveMissionId() == dock_mission_id) {
    return true;
  }
  return std::any_of(
      mission_queue_.begin(), mission_queue_.end(), [&](const QueuedMission& mission) {
        return mission.profile.mission_id == dock_mission_id;
      });
}

bool MissionRunnerNode::QueueDockMission(const robot_tasks::MissionProfile& dock_profile, const std::string& reason) {
  const auto admission = AdmitQueuedMission(
      QueuedMission{dock_profile, dock_mission_file_, dock_priority_, 0}, false, false, "", "");
  if (!admission.success) {
    RCLCPP_ERROR(get_logger(), "cannot queue return to dock: %s", admission.message.c_str());
    return false;
  }
  queue_running_ = true;
  queue_start_requested_ = true;
  SetState("QUEUED", reason + ": return to dock queued", true);
  return true;
}

void MissionRunnerNode::RequestDockReturn(
    const std::string& reason,
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (restart_recovery_required_) {
    if (response != nullptr) {
      response->success = false;
      response->message = "mission dispatch requires restart reconciliation";
    }
    return;
  }
  std::string message;
  const auto dock_profile = LoadDockProfile(&message);
  robot_tasks::DockReturnRequest request;
  request.dock_profile_available = dock_profile.has_value();
  request.load_error_message = message;
  request.dock_already_requested_or_running =
      dock_profile.has_value() && DockAlreadyRequestedOrRunning(dock_profile->mission_id);
  request.mission_active = RunnerBusy();
  const auto decision = robot_tasks::PlanDockReturn(request);

  if (decision.set_error_state) {
    SetState("ERROR", decision.error_message, false);
    if (response != nullptr) {
      response->success = decision.response_success;
      response->message = decision.response_message;
    }
    return;
  }
  if (decision.branch == "already_requested") {
    if (response != nullptr) {
      response->success = decision.response_success;
      response->message = decision.response_message;
    }
    return;
  }

  if (decision.queue_dock_mission && decision.cancel_active_mission) {
    CancelResult result{CancelOutcome::kRejected, "mission queue sequence exhausted"};
    if (next_queue_sequence_ != std::numeric_limits<std::uint64_t>::max()) {
      auto queue = mission_queue_;
      queue.push_back({*dock_profile, dock_mission_file_, dock_priority_, next_queue_sequence_});
      robot_tasks::SortMissionQueue(queue);
      result = RequestActiveMissionCancel(reason + ": canceling active mission before docking",
          std::move(queue), next_queue_sequence_ + 1, [&] {
            SetState("QUEUED", reason + ": return to dock queued", true);
          });
    }
    if (response) {
      response->success = static_cast<bool>(result);
      response->message = result ? decision.response_message : result.message;
    }
    return;
  }

  if (decision.queue_dock_mission) {
    const bool queued = QueueDockMission(*dock_profile, reason);
    if (response != nullptr) {
      response->success = queued && decision.response_success;
      response->message = queued ? decision.response_message : "cannot queue return to dock";
    }
    return;
  }

  if (decision.dispatch_dock_mission) {
    if (dispatch_held_) {
      const bool queued = QueueDockMission(*dock_profile, reason);
      if (response != nullptr) {
        response->success = queued;
        response->message = queued ? "return to dock queued pending explicit dispatch release"
                                   : "cannot queue return to dock";
      }
      return;
    }
    if (!action_client_->wait_for_action_server(std::chrono::milliseconds(server_timeout_ms_))) {
      SetState("ERROR", "navigate sequence action server unavailable", true);
      if (response) {
        response->success = false;
        response->message = last_message_;
      }
      return;
    }
    const auto goal = BuildMissionGoal(*dock_profile);
    auto fields = std::tie(profile_, mission_file_, queue_running_, queue_start_requested_,
                           checkpoint_dispatch_id_, paused_, cancellation_requested_,
                           current_goal_handle_, active_station_transport_id_, mission_active_);
    const auto before = std::apply([](const auto&... values) { return std::tuple(values...); }, fields);
    profile_ = *dock_profile;
    mission_file_ = dock_mission_file_;
    queue_running_ = queue_start_requested_ = false;
    checkpoint_dispatch_id_ = dock_profile->mission_id;
    paused_.Reset();
    cancellation_requested_ = false;
    current_goal_handle_.reset();
    active_station_transport_id_.clear();
    mission_active_ = true;
    const bool saved = PersistRestartState();
    checkpoint_dispatch_id_.clear();
    if (!saved) {
      fields = before;
      if (response) {
        response->success = false;
        response->message = "cannot persist mission restart state";
      }
      return;
    }
    if (active_recovery_mission_id_ != dock_profile->mission_id) {
      active_recovery_mission_id_ = dock_profile->mission_id;
      current_failure_retry_count_ = 0;
    }
    SendMissionGoal(goal, response, "return to dock mission sent");
  }
}

void MissionRunnerNode::HandleChassisState(const robot_interfaces::msg::ChassisState& state) {
  current_battery_voltage_ = state.battery_voltage;
  robot_tasks::LowBatteryDockRequest request;
  request.enabled = return_to_dock_on_low_battery_;
  request.battery_voltage = state.battery_voltage;
  request.threshold_voltage = dock_low_battery_voltage_;
  request.request_already_sent = low_battery_dock_request_sent_;
  const auto decision = robot_tasks::PlanLowBatteryDock(request);
  low_battery_dock_request_sent_ = decision.low_battery_request_sent;
  if (decision.request_dock_return) {
    RequestDockReturn(decision.reason, nullptr);
  }
}

void MissionRunnerNode::ApplyMissionResultPostActions(
    const robot_tasks::MissionResultWorkflowDecision& result_decision,
    const bool completed_dock,
    const std::optional<robot_tasks::MissionProfile>& dock_profile) {
  robot_tasks::MissionResultPostActionRequest request;
  request.mission_succeeded = result_decision.mission_succeeded;
  request.return_to_dock_after_mission = return_to_dock_after_mission_;
  request.completed_dock = completed_dock;
  request.mission_queue_empty = mission_queue_.empty();
  request.dock_profile_available = dock_profile.has_value();
  request.existing_queue_start_requested = queue_start_requested_;
  request.auto_start_queue = auto_start_queue_;
  request.queue_running = queue_running_;
  const auto post_actions = robot_tasks::PlanMissionResultPostActions(request);
  if (post_actions.queue_dock_after_result &&
      !QueueDockMission(*dock_profile, "mission queue completed")) {
    return;
  }
  queue_start_requested_ = post_actions.queue.queue_start_requested;
  queue_running_ = post_actions.queue.queue_running;
}

void MissionRunnerNode::MarkResourceOccupiedForMission(const std::string& mission_id) {
  robot_tasks::MarkResourceOccupiedForMission(
      facility_reservations_, facility_resource_by_mission_, mission_id);
}

void MissionRunnerNode::ReleaseResourceForMission(const std::string& mission_id) {
  robot_tasks::ReleaseResourceForMission(
      facility_reservations_, facility_resource_by_mission_, mission_id);
}

void MissionRunnerNode::ReleaseAllResourcesForMission(const std::string& mission_id) {
  if (traffic_service_ && traffic_service_->PersistenceEnabled()) {
    robot_tasks::RouteLockMap ignored_route_locks;
    robot_tasks::RouteLockReservationMap ignored_route_reservations;
    robot_tasks::TickMissionResourceCleanupBehaviorTree(
        robot_tasks::MissionResourceCleanupBehaviorTreeInput{
            facility_reservations_, facility_resource_by_mission_, ignored_route_locks,
            ignored_route_reservations, mission_id});
    traffic_service_->ReleaseRouteLocksForMission(mission_id);
    return;
  }
  robot_tasks::TickMissionResourceCleanupBehaviorTree(
      robot_tasks::MissionResourceCleanupBehaviorTreeInput{
          facility_reservations_, facility_resource_by_mission_, context_.route_locks,
          context_.route_locks_by_mission, mission_id});
}

void MissionRunnerNode::CompleteDockingMission(const std::string& mission_id) {
  const auto transition = robot_tasks::CompleteDockingSubflow(
      dock_states_, dock_by_mission_, facility_reservations_, facility_resource_by_mission_,
      mission_id);
  if (!transition.changed) {
    return;
  }
  RecordMissionEventFor(
      mission_id, transition.event_state, transition.previous_state,
      transition.event_message, transition.event_recoverable);
}

bool MissionRunnerNode::HandleDockingContactFailure(const std::string& mission_id) {
  const auto transition = robot_tasks::StageDockingContactRetry(
      dock_states_, dock_by_mission_, facility_reservations_, facility_resource_by_mission_,
      mission_id);
  if (!transition.changed) {
    return false;
  }
  RecordMissionEventFor(
      mission_id, transition.event_state, transition.previous_state,
      transition.event_message, transition.event_recoverable);
  return true;
}

void MissionRunnerNode::MarkDockingMissionTerminal(
    const std::string& mission_id, const std::string& state, const std::string& message) {
  const auto transition = robot_tasks::MarkDockingSubflowTerminal(
      dock_states_, dock_by_mission_, mission_id, state, message);
  if (!transition.changed) {
    return;
  }
  RecordMissionEventFor(
      mission_id, transition.event_state, transition.previous_state,
      transition.event_message, transition.event_recoverable);
}

void MissionRunnerNode::PublishPayloadState() {
  robot_interfaces::msg::PayloadState state;
  state.header.stamp = now();
  state.loaded = payload_loaded_;
  state.payload_id = payload_id_;
  state.weight_kg = payload_weight_kg_;
  state.capacity_kg = payload_capacity_kg_;
  state.top_module_type = top_module_type_;
  state.state = payload_state_;
  state.last_action = payload_last_action_;
  state.message = payload_message_;
  payload_state_pub_->publish(state);
}

void MissionRunnerNode::PublishLocalizationHealth() {
  robot_interfaces::msg::LocalizationHealth state;
  state.header.stamp = now();
  state.localized = localization_localized_;
  state.state = localization_state_;
  state.covariance_xy = localization_covariance_xy_;
  state.covariance_threshold = localization_covariance_threshold_;
  state.station_id = localization_station_id_;
  state.message = localization_message_;
  localization_health_pub_->publish(state);
}

void MissionRunnerNode::PublishSafetyState() {
  robot_interfaces::msg::SafetyState state;
  state.header.stamp = now();
  state.obstacle_blocked = safety_obstacle_blocked_;
  state.safety_stop = safety_obstacle_blocked_;
  state.state = SafetyStateName();
  state.runtime_speed_limit_mps = safety_runtime_speed_limit_mps_;
  state.zone_speed_limit_mps = safety_zone_speed_limit_mps_;
  state.effective_speed_limit_mps = EffectiveSafetySpeedLimit();
  state.stop_reason = safety_stop_reason_;
  state.blockage_id = safety_blockage_id_;
  state.mission_id = safety_mission_id_;
  state.message = safety_message_;
  safety_state_pub_->publish(state);
}
