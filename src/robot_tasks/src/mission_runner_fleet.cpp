#include "mission_runner_node.hpp"

using namespace std::chrono_literals;
using robot_tasks::SanitizeId;

template <typename ResponseT>
void MissionRunnerNode::RejectSubmitOrder(
    const std::shared_ptr<ResponseT>& response,
    const std::string& message) const {
  response->accepted = false;
  response->reject_reason = message;
  response->message = message;
  response->queue_size = static_cast<int>(mission_queue_.size());
}

template <typename ResponseT>
void MissionRunnerNode::FillSubmitOrderResponse(
    const std::shared_ptr<ResponseT>& response,
    const bool success, const std::string& message, const std::string& mission_id,
    const std::vector<std::string>& mission_ids, const int queue_size) const {
  response->accepted = success;
  response->reject_reason = success ? "" : message;
  response->message = message;
  response->mission_id =
      !mission_id.empty() ? mission_id : (mission_ids.empty() ? "" : mission_ids.front());
  response->mission_ids = mission_ids;
  if (response->mission_ids.empty() && !response->mission_id.empty()) {
    response->mission_ids.push_back(response->mission_id);
  }
  response->queue_size = queue_size;
}

void MissionRunnerNode::SubmitOrder(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitOrder::Response>& response) {
  const auto route_result = robot_tasks::TickSubmitOrderBehaviorTree(
      robot_tasks::SubmitOrderBehaviorTreeInput{robot_tasks::SubmitOrderInput{
          request->order_id, request->order_type, request->priority, request->payload_json,
          request->tags}});
  if (!route_result.success || !route_result.route.has_value()) {
    RejectSubmitOrder(
        response,
        route_result.message.empty() ? "unhandled order_type route" : route_result.message);
    return;
  }
  const auto& route = *route_result.route;

  if (route.kind == robot_tasks::SubmitOrderKind::kTransport) {
    auto typed_request = std::make_shared<robot_interfaces_business::srv::SubmitTransportOrder::Request>();
    typed_request->order_id = route.order_id;
    typed_request->frame_id = route.frame_id;
    typed_request->pickup_x = route.pickup_x;
    typed_request->pickup_y = route.pickup_y;
    typed_request->pickup_yaw = route.pickup_yaw;
    typed_request->dropoff_x = route.dropoff_x;
    typed_request->dropoff_y = route.dropoff_y;
    typed_request->dropoff_yaw = route.dropoff_yaw;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitTransportOrder::Response>();
    SubmitTransportOrder(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message,
        typed_response->mission_id, {}, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kStationTransport) {
    auto typed_request =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>();
    typed_request->order_id = route.order_id;
    typed_request->pickup_station = route.pickup_station;
    typed_request->dropoff_station = route.dropoff_station;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>();
    SubmitStationTransportOrder(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message,
        typed_response->mission_id, {}, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kStationOrderBatch) {
    auto typed_request =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationOrderBatch::Request>();
    typed_request->batch_id = route.batch_id;
    typed_request->order_ids = route.order_ids;
    typed_request->pickup_station_ids = route.pickup_station_ids;
    typed_request->dropoff_station_ids = route.dropoff_station_ids;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    typed_request->continue_on_error = route.continue_on_error;
    auto typed_response =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationOrderBatch::Response>();
    SubmitStationOrderBatch(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kStationSequence) {
    auto typed_request =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>();
    typed_request->order_id = route.order_id;
    typed_request->station_ids = route.station_ids;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>();
    SubmitStationSequenceTask(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kFleetStation) {
    auto typed_request =
        std::make_shared<robot_interfaces_fleet::srv::SubmitFleetStationTask::Request>();
    typed_request->task_id = route.task_id;
    typed_request->required_capability = route.required_capability;
    typed_request->pickup_station = route.pickup_station;
    typed_request->dropoff_station = route.dropoff_station;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_fleet::srv::SubmitFleetStationTask::Response>();
    SubmitFleetStationTask(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message,
        typed_response->mission_id, {}, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kBusiness) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitBusinessOrder::Request>();
    typed_request->business_order_id = route.business_order_id;
    typed_request->business_type = route.business_type;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitBusinessOrder::Response>();
    SubmitBusinessOrder(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kScenarioTask) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitScenarioTask::Request>();
    typed_request->scenario_id = route.scenario_id;
    typed_request->task_id = route.task_id;
    typed_request->order_id = route.order_id;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitScenarioTask::Response>();
    SubmitScenarioTask(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message,
        typed_response->mission_id, {}, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kScenarioWorkflow) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitScenarioWorkflow::Request>();
    typed_request->scenario_id = route.scenario_id;
    typed_request->workflow_id = route.workflow_id;
    typed_request->order_id = route.order_id;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitScenarioWorkflow::Response>();
    SubmitScenarioWorkflow(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kVda5050) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitVda5050Order::Request>();
    typed_request->order_id = route.order_id;
    typed_request->serial_number = route.serial_number;
    typed_request->pickup_node_id = route.pickup_node_id;
    typed_request->dropoff_node_id = route.dropoff_node_id;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    typed_request->preempt_current = route.preempt_current;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitVda5050Order::Response>();
    SubmitVda5050Order(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message,
        typed_response->mission_id, {}, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kPickingWave) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitPickingWave::Request>();
    typed_request->wave_id = route.wave_id;
    typed_request->sku_id = route.sku_id;
    typed_request->tote_id = route.tote_id;
    typed_request->pick_station = route.pick_station;
    typed_request->dropoff_station = route.dropoff_station;
    typed_request->quantity = route.quantity;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitPickingWave::Response>();
    SubmitPickingWave(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kReplenishment) {
    auto typed_request =
        std::make_shared<robot_interfaces_business::srv::SubmitReplenishmentOrder::Request>();
    typed_request->order_id = route.order_id;
    typed_request->sku_id = route.sku_id;
    typed_request->tote_id = route.tote_id;
    typed_request->source_station = route.source_station;
    typed_request->line_station = route.line_station;
    typed_request->quantity = route.quantity;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitReplenishmentOrder::Response>();
    SubmitReplenishmentOrder(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  if (route.kind == robot_tasks::SubmitOrderKind::kMilkRun) {
    auto typed_request = std::make_shared<robot_interfaces_business::srv::SubmitMilkRun::Request>();
    typed_request->run_id = route.run_id;
    typed_request->tote_id = route.tote_id;
    typed_request->station_ids = route.station_ids;
    typed_request->priority = route.priority;
    typed_request->start_if_idle = route.start_if_idle;
    auto typed_response =
        std::make_shared<robot_interfaces_business::srv::SubmitMilkRun::Response>();
    SubmitMilkRun(typed_request, typed_response);
    FillSubmitOrderResponse(
        response, typed_response->success, typed_response->message, "",
        typed_response->mission_ids, typed_response->queue_size);
    return;
  }

  RejectSubmitOrder(response, "unhandled order_type route");
}

std::optional<robot_tasks::FleetCatalog> MissionRunnerNode::LoadFleet(std::string* message) const {
  auto catalog = robot_tasks::LoadFleetCatalog(fleet_file_);
  TruncateFleet(catalog);
  if (!catalog.has_value()) {
    if (message != nullptr) {
      *message = "failed to load fleet catalog: " + fleet_file_;
    }
    return std::nullopt;
  }
  ApplyRuntimeFleetState(*catalog);
  return catalog;
}

void MissionRunnerNode::ApplyRuntimeFleetState(robot_tasks::FleetCatalog& catalog) const {
  robot_tasks::ApplyRuntimeFleetState(catalog, runtime_fleet_state_);
}

std::string MissionRunnerNode::JoinIds(const std::vector<std::string>& ids) const {
  std::string result;
  for (const auto& id : ids) {
    if (!result.empty()) {
      result += ",";
    }
    result += id;
  }
  return result;
}

void MissionRunnerNode::ListFleetRobots(
    const std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::ListFleetRobots::Response>& response) {
  std::string message;
  const auto catalog = LoadFleet(&message);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto projection = robot_tasks::BuildFleetRobotListProjection(
      *catalog,
      robot_tasks::FleetRobotListRequest{request->include_disabled, request->capability});
  response->success = projection.success;
  response->robot_ids = projection.robot_ids;
  response->enabled = projection.enabled;
  response->states = projection.states;
  response->battery_voltage = projection.battery_voltage;
  response->current_station_ids = projection.current_station_ids;
  response->capabilities = projection.capabilities;
  response->message = projection.message;
}

void MissionRunnerNode::UpdateFleetRobotState(
    const std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::UpdateFleetRobotState::Response>& response) {
  const auto robot_id = SanitizeId(request->robot_id);
  response->robot_id = robot_id;
  auto base_catalog = robot_tasks::LoadFleetCatalog(fleet_file_);
  TruncateFleet(base_catalog);
  if (!base_catalog.has_value()) {
    response->success = false;
    response->message = "failed to load fleet catalog: " + fleet_file_;
    return;
  }
  std::optional<robot_tasks::StationCatalog> stations;
  if (request->update_current_station_id) {
    stations = robot_tasks::LoadStationCatalog(context_.station_file);
    if (!stations.has_value()) {
      response->success = false;
      response->message = "failed to load station catalog: " + context_.station_file;
      return;
    }
  }

  const auto decision = robot_tasks::PlanFleetRuntimeStateUpdate(
      robot_tasks::FleetRuntimeUpdateRequest{
          robot_id, request->enabled, SanitizeId(request->state),
          request->battery_voltage, SanitizeId(request->current_station_id),
          request->update_enabled, request->update_state,
          request->update_battery_voltage, request->update_current_station_id},
      *base_catalog, stations.has_value() ? &*stations : nullptr, runtime_fleet_state_);
  response->success = decision.success;
  response->message = decision.message;
  if (!decision.success) {
    return;
  }
  runtime_fleet_state_[robot_id] = decision.runtime_state;
  response->enabled = decision.effective_robot.enabled;
  response->state = decision.effective_robot.state;
  response->battery_voltage = decision.effective_robot.battery_voltage;
  response->current_station_id = decision.effective_robot.current_station_id;
}

void MissionRunnerNode::UpdateRemoteTaskState(
    const std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::UpdateRemoteTaskState::Response>& response) {
  const auto task_id = SanitizeId(request->task_id);
  if (restart_recovery_required_) {
    response->task_id = task_id;
    response->message = "remote task state requires restart reconciliation";
    return;
  }
  const auto state = SanitizeId(request->state);
  const auto decision = robot_tasks::PlanRemoteFleetTaskStateUpdate(
      robot_tasks::RemoteFleetTaskUpdateRequest{task_id, state, request->message},
      remote_tasks_);
  if (decision.mutate_state) {
    const auto previous = remote_tasks_.at(task_id);
    remote_tasks_[task_id] = decision.task;
    if (!PersistRestartState()) {
      remote_tasks_[task_id] = previous;
      response->task_id = task_id;
      response->message = "cannot persist remote task state";
      return;
    }
    RecordMissionEventFor(
        decision.event_mission_id, decision.event_state, decision.event_previous_state,
        decision.event_message, decision.event_recoverable);
  }
  response->success = decision.success;
  response->task_id = task_id;
  response->assigned_robot_id = decision.task.assigned_robot_id;
  response->state = decision.task.state;
  response->message = decision.response_message;
}

void MissionRunnerNode::ForwardRemoteControl(
    const std::shared_ptr<rmw_request_id_t>& header,
    const std::shared_ptr<RemoteControl::Request>& request) {
  RemoteControl::Response fallback;
  fallback.task_id = request->task_id;
  fallback.execution_id = request->execution_id;
  fallback.revision = request->revision;
  const auto task = remote_tasks_.find(request->task_id);
  const bool recovered_query = restart_recovery_required_ && recovered_state_ &&
      request->operation == RemoteControl::Request::QUERY &&
      request->execution_id != 0 && request->revision != 0 && task != remote_tasks_.end();
  if (restart_recovery_required_) {
    fallback.result = "RECOVERY_REQUIRED";
    fallback.message = "remote task state requires restart reconciliation";
    if (!recovered_query) {
      remote_control_srv_->send_response(*header, fallback);
      return;
    }
    const auto key = std::make_tuple(request->task_id, request->execution_id, request->revision);
    const auto saved = recovered_state_->receipts.find(key);
    if (saved != recovered_state_->receipts.end()) {
      fallback.success = saved->second.success;
      fallback.message = saved->second.message;
      fallback.latest_revision = saved->second.latest_revision;
      fallback.result = saved->second.result;
      remote_control_srv_->send_response(*header, fallback);
      return;
    }
  } else if (task == remote_tasks_.end()) {
    fallback.result = "REJECTED";
    fallback.message = "unknown remote task";
    remote_control_srv_->send_response(*header, fallback);
    return;
  }
  auto& client = remote_control_clients_[task->second.assigned_robot_id];
  if (!client) {
    client = create_client<RemoteControl>(
        "/v2/remote_task_control/" + task->second.assigned_robot_id);
  }
  if (!recovered_query) {
    fallback.result = "UNKNOWN";
    fallback.message = "agent receipt unavailable; query using original execution and revision";
  }
  if (!client->service_is_ready()) {
    remote_control_srv_->send_response(*header, fallback);
    return;
  }

  const auto relay_id = ++remote_control_relay_id_;
  const auto request_id = client->async_send_request(
      request, [this, relay_id, recovered_query](RemoteControlClient::SharedFuture future) {
        const auto pending = remote_control_pending_.find(relay_id);
        if (pending == remote_control_pending_.end()) {
          return;
        }
        auto response = future.get();
        if (recovered_query) {
          auto& fallback = pending->second.fallback;
          if (MatchesRemoteReply(*response, fallback) && response->result != "UNKNOWN" &&
              response->result != "RECOVERY_REQUIRED") {
            remote_control_srv_->send_response(*pending->second.header, *response);
          } else {
            remote_control_srv_->send_response(*pending->second.header, fallback);
          }
        } else if (restart_checkpoint_enabled_ &&
                   !SaveConfirmedRemoteReceipt(*response, pending->second.fallback)) {
          pending->second.fallback.message = "cannot persist confirmed agent receipt";
          remote_control_srv_->send_response(*pending->second.header, pending->second.fallback);
        } else {
          remote_control_srv_->send_response(*pending->second.header, *response);
        }
        remote_control_pending_.erase(pending);
      }).request_id;
  remote_control_pending_.emplace(
      relay_id, PendingRemoteControl{header, client, request_id,
          std::chrono::steady_clock::now() + std::chrono::seconds(2), std::move(fallback)});
}

void MissionRunnerNode::ExpireRemoteControlRequests() {
  const auto now = std::chrono::steady_clock::now();
  for (auto it = remote_control_pending_.begin(); it != remote_control_pending_.end();) {
    auto& pending = it->second;
    if (now < pending.deadline) {
      ++it;
      continue;
    }
    pending.client->remove_pending_request(pending.client_request_id);
    remote_control_srv_->send_response(*pending.header, pending.fallback);
    it = remote_control_pending_.erase(it);
  }
}

void MissionRunnerNode::TruncateFleet(std::optional<robot_tasks::FleetCatalog>& catalog) const {
  if (catalog.has_value() && fleet_size_ > 0 &&
      catalog->robots.size() > static_cast<std::size_t>(fleet_size_)) {
    catalog->robots.resize(static_cast<std::size_t>(fleet_size_));
  }
}

void MissionRunnerNode::ListRemoteTasks(
    const std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::ListRemoteTasks::Response>& response)
    const {
  // Agents use the dispatched-state filter as an admission channel.
  // Recovery exposes the index for inspection without offering work again.
  if (restart_recovery_required_ &&
      (!recovered_state_ || SanitizeId(request->state) == "DISPATCHED_REMOTE")) {
    response->success = false;
    response->message = "remote task state requires restart reconciliation";
    return;
  }
  const auto robot_filter = SanitizeId(request->robot_id);
  const auto state_filter = SanitizeId(request->state);
  std::vector<const RemoteTaskState*> tasks;
  for (const auto& item : remote_tasks_) {
    if ((!robot_filter.empty() && item.second.assigned_robot_id != robot_filter) ||
        (!state_filter.empty() && item.second.state != state_filter)) {
      continue;
    }
    tasks.push_back(&item.second);
  }
  std::sort(tasks.begin(), tasks.end(), [](const auto* a, const auto* b) {
    return a->task_id < b->task_id;
  });
  for (const auto* task : tasks) {
    response->task_ids.push_back(task->task_id);
    response->assigned_robot_ids.push_back(task->assigned_robot_id);
    response->pickup_stations.push_back(task->pickup_station);
    response->dropoff_stations.push_back(task->dropoff_station);
    response->priorities.push_back(task->priority);
    response->states.push_back(task->state);
  }
  response->success = true;
  response->message = "loaded " + std::to_string(tasks.size()) + " remote task(s)";
}

std::optional<robot_tasks::FleetRobotTaskScore> MissionRunnerNode::SelectFleetStationTaskCandidate(
    const std::string& required_capability, const std::string& pickup_station,
    const std::string& dropoff_station, std::string* selected_robot_id,
    std::string* message) const {
  const auto catalog = LoadFleet(message);
  if (!catalog.has_value()) {
    return std::nullopt;
  }
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!stations.has_value()) {
    if (message != nullptr) {
      *message = "failed to load station catalog: " + context_.station_file;
    }
    return std::nullopt;
  }
  robot_tasks::FleetRobotTaskScore selected_score;
  const auto* selected = robot_tasks::SelectFleetRobotForStationTask(
      *catalog, *stations, required_capability, pickup_station, dropoff_station, {},
      &selected_score);
  if (selected == nullptr) {
    if (message != nullptr) {
      *message = "no available fleet robot with capability: " + required_capability;
    }
    return std::nullopt;
  }
  if (selected_robot_id != nullptr) {
    *selected_robot_id = selected->id;
  }
  if (selected_score.robot_id.empty()) {
    selected_score.robot_id = selected->id;
    selected_score.battery_voltage = selected->battery_voltage;
  }
  return selected_score;
}

void MissionRunnerNode::PreviewFleetStationTask(
    const std::shared_ptr<robot_interfaces_fleet::srv::PreviewFleetStationTask::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::PreviewFleetStationTask::Response>& response) {
  const auto required_capability =
      request->required_capability.empty() ? "station_transport" : request->required_capability;
  std::string message;
  std::string selected_robot_id;
  const auto score = SelectFleetStationTaskCandidate(
      required_capability, request->pickup_station, request->dropoff_station,
      &selected_robot_id, &message);
  if (!score.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  response->success = true;
  response->assigned_robot_id = selected_robot_id;
  response->local_robot = selected_robot_id == robot_id_;
  response->approach_distance_m = score->approach_distance_m;
  response->task_distance_m = score->task_distance_m;
  response->estimated_total_distance_m = score->total_distance_m;
  response->battery_voltage = score->battery_voltage;
  response->message = "preview selected " + selected_robot_id +
                      " estimated_total_distance_m=" +
                      std::to_string(score->total_distance_m);
}

void MissionRunnerNode::SubmitFleetStationTask(
    const std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Request>& request,
    const std::shared_ptr<robot_interfaces_fleet::srv::SubmitFleetStationTask::Response>& response) {
  if (HealthDispatchBlocked()) {
    response->success = false;
    response->message = "new remote fleet dispatch paused by /system_health/speed_cap";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  if (restart_recovery_required_) {
    response->success = false;
    response->message = "remote task dispatch requires restart reconciliation";
    return;
  }
  const auto required_capability =
      request->required_capability.empty() ? "station_transport" : request->required_capability;
  std::string message;
  std::string selected_robot_id;
  const auto selected_score = SelectFleetStationTaskCandidate(
      required_capability, request->pickup_station, request->dropoff_station,
      &selected_robot_id, &message);
  if (!selected_score.has_value()) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->assigned_robot_id = selected_robot_id;
  const auto sanitized_task_id = SanitizeId(request->task_id);
  const bool automatic_id = sanitized_task_id.empty();
  auto sequence = next_fleet_task_sequence_;
  if (automatic_id) {
    while (sequence != std::numeric_limits<std::uint64_t>::max() &&
           (remote_tasks_.count("fleet_task_" + std::to_string(sequence)) ||
            MissionIdActiveOrQueued("station_order_fleet_fleet_task_" +
                                    std::to_string(sequence)))) {
      ++sequence;
    }
    if (sequence == std::numeric_limits<std::uint64_t>::max()) {
      response->success = false;
      response->message = "fleet task sequence exhausted";
      response->queue_size = static_cast<int>(mission_queue_.size());
      return;
    }
  }
  const auto task_id = automatic_id ? "fleet_task_" + std::to_string(sequence)
                                    : sanitized_task_id;
  const auto dispatch_decision = robot_tasks::PlanFleetStationTaskDispatch(
      robot_tasks::FleetStationTaskDispatchRequest{
          task_id, selected_robot_id, robot_id_, request->pickup_station,
          request->dropoff_station, current_state_, selected_score->total_distance_m,
          request->priority},
      remote_tasks_);
  if (!dispatch_decision.success) {
    response->success = false;
    response->task_id = task_id;
    response->queue_size = static_cast<int>(mission_queue_.size());
    response->message = dispatch_decision.response_message;
    return;
  }
  if (dispatch_decision.dispatch_remote) {
    remote_tasks_[task_id] = dispatch_decision.remote_task;
    if (!PersistRestartState()) {
      remote_tasks_.erase(task_id);
      response->success = false;
      response->task_id = task_id;
      response->queue_size = static_cast<int>(mission_queue_.size());
      response->message = "cannot persist remote task assignment";
      return;
    }
    if (automatic_id) {
      next_fleet_task_sequence_ = sequence + 1;
    }
    RecordMissionEventFor(
        dispatch_decision.event_mission_id, dispatch_decision.event_state,
        dispatch_decision.event_previous_state, dispatch_decision.event_message,
        dispatch_decision.event_recoverable);
    response->success = true;
    response->task_id = task_id;
    response->mission_id = dispatch_decision.mission_id;
    response->queue_size = static_cast<int>(mission_queue_.size());
    response->estimated_total_distance_m = selected_score->total_distance_m;
    response->message = dispatch_decision.response_message;
    return;
  }

  auto station_request =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>();
  station_request->order_id = dispatch_decision.station_order_id;
  station_request->pickup_station = request->pickup_station;
  station_request->dropoff_station = request->dropoff_station;
  station_request->priority = request->priority;
  station_request->start_if_idle = request->start_if_idle;
  station_request->preempt_current = request->preempt_current;
  auto station_response =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>();
  SubmitStationTransportOrder(station_request, station_response);

  if (automatic_id && station_response->success) {
    next_fleet_task_sequence_ = sequence + 1;
  }
  response->success = station_response->success;
  response->task_id = task_id;
  response->mission_id = station_response->mission_id;
  response->queue_size = station_response->queue_size;
  response->estimated_total_distance_m = selected_score->total_distance_m;
  response->message = station_response->success
                          ? "assigned fleet task " + task_id + " to " + selected_robot_id +
                                " estimated_total_distance_m=" +
                                std::to_string(selected_score->total_distance_m) +
                                ": " + station_response->message
                          : "fleet task rejected by station order chain: " +
                                station_response->message;
}

void MissionRunnerNode::SubmitVda5050Order(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitVda5050Order::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitVda5050Order::Response>& response) {
  const auto decision = robot_tasks::PlanVda5050StationOrder(
      robot_tasks::Vda5050StationOrderRequest{
          SanitizeId(request->order_id), SanitizeId(request->serial_number),
          SanitizeId(request->pickup_node_id), SanitizeId(request->dropoff_node_id),
          request->priority, request->start_if_idle, request->preempt_current});
  response->order_id = decision.order_id;
  response->serial_number = decision.serial_number;
  response->queue_size = static_cast<int>(mission_queue_.size());
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    return;
  }

  auto station_request =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>();
  station_request->order_id = decision.station_order_id;
  station_request->pickup_station = decision.pickup_station;
  station_request->dropoff_station = decision.dropoff_station;
  station_request->priority = decision.priority;
  station_request->start_if_idle = decision.start_if_idle;
  station_request->preempt_current = decision.preempt_current;
  auto station_response =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>();
  SubmitStationTransportOrder(station_request, station_response);

  response->success = station_response->success;
  response->mission_id = station_response->mission_id;
  response->queue_size = station_response->queue_size;
  response->message = station_response->success
                          ? decision.message + ": " +
                                station_response->message
                          : "vda5050 order rejected by station order chain: " +
                                station_response->message;
}

void MissionRunnerNode::GetOperatorSnapshot(
    const std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::GetOperatorSnapshot::Response>& response) const {
  std::string message;
  const auto fleet = LoadFleet(&message);
  const auto facilities = LoadFacilities(&message);
  const auto business_orders = LoadBusinessOrders(&message);
  const auto projection = robot_tasks::BuildOperatorSnapshotProjection(
      robot_tasks::OperatorSnapshotRequest{
          current_state_,
          previous_state_,
          ActiveMissionId(),
          last_message_,
          recoverable_,
          RunnerBusy(),
          paused_.paused(),
          mission_queue_,
          paused_workflow_orders_,
          fleet.has_value() ? &*fleet : nullptr,
          &remote_tasks_,
          facilities.has_value() ? &*facilities : nullptr,
          &facility_reservations_,
          business_orders.has_value() ? &*business_orders : nullptr,
          mission_events_,
          request->event_limit});

  response->success = projection.success;
  response->mission_state = projection.mission_state;
  response->previous_mission_state = projection.previous_mission_state;
  response->active_mission_id = projection.active_mission_id;
  response->mission_message = projection.mission_message;
  response->recoverable = projection.recoverable;
  response->mission_active = projection.mission_active;
  response->paused = projection.paused;
  response->queue_size = projection.queue_size;
  response->queued_mission_ids = projection.queued_mission_ids;
  response->queued_priorities = projection.queued_priorities;
  response->paused_workflow_order_ids = projection.paused_workflow_order_ids;
  response->fleet_robot_ids = projection.fleet_robot_ids;
  response->fleet_enabled = projection.fleet_enabled;
  response->fleet_states = projection.fleet_states;
  response->fleet_battery_voltage = projection.fleet_battery_voltage;
  response->fleet_current_station_ids = projection.fleet_current_station_ids;
  response->fleet_capabilities = projection.fleet_capabilities;
  response->remote_task_ids = projection.remote_task_ids;
  response->remote_task_robot_ids = projection.remote_task_robot_ids;
  response->remote_task_states = projection.remote_task_states;
  response->facility_resource_ids = projection.facility_resource_ids;
  response->facility_resource_types = projection.facility_resource_types;
  response->facility_station_ids = projection.facility_station_ids;
  response->facility_available = projection.facility_available;
  response->facility_status = projection.facility_status;
  response->business_types = projection.business_types;
  response->business_scenario_ids = projection.business_scenario_ids;
  response->business_workflow_ids = projection.business_workflow_ids;
  response->recent_event_stamp = projection.recent_event_stamp;
  response->recent_event_mission_ids = projection.recent_event_mission_ids;
  response->recent_event_states = projection.recent_event_states;
  response->recent_event_messages = projection.recent_event_messages;
  response->message = projection.message;
}
