#include "mission_runner_node.hpp"

using namespace std::chrono_literals;
using robot_tasks::SanitizeId;

namespace {

double PathLength(const nav_msgs::msg::Path& path) {
  double distance_m = 0.0;
  for (std::size_t i = 1; i < path.poses.size(); ++i) {
    const auto& previous = path.poses[i - 1].pose.position;
    const auto& current = path.poses[i].pose.position;
    distance_m += std::hypot(current.x - previous.x, current.y - previous.y);
  }
  return distance_m;
}

}  // namespace

bool MissionRunnerNode::MissionBelongsToStationOrderBatch(
    const std::string& mission_id, const std::string& batch_id) const {
  return robot_tasks::MissionBelongsToStationOrderBatch(mission_id, batch_id);
}

void MissionRunnerNode::EstimateMission(
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateMissionCost::Response>& response) {
  std::optional<robot_tasks::MissionProfile> profile;
  if (request->mission_file.empty()) {
    if (!profile_.has_value()) {
      LoadProfile(nullptr);
    }
    profile = profile_;
  } else {
    profile = robot_tasks::LoadMissionProfile(request->mission_file);
  }
  if (!profile.has_value()) {
    response->success = false;
    response->message = "failed to load mission profile for estimate";
    return;
  }
  FillEstimateResponse(
      *profile, request->nominal_speed_mps, request->battery_voltage, response.get());
}

void MissionRunnerNode::SubmitTransportOrder(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitTransportOrder::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitTransportOrder::Response>& response) {
  const auto previous_order_sequence = next_transport_order_sequence_;
  auto profile = CreateTransportOrderProfile(*request, response);
  if (!profile.has_value()) {
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto duplicate_gate = robot_tasks::PlanMissionSubmitGate(
      robot_tasks::MissionSubmitGateRequest{
          profile->mission_id, "transport order", "transport order",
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
          profile->mission_id, "transport order", "transport order", false, preflight});
  if (!gate.accepted) {
    response->success = false;
    response->mission_id = gate.mission_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto admission = AdmitQueuedMission(
      QueuedMission{*profile, "transport_order:" + profile->mission_id, request->priority,
                    0},
      request->start_if_idle, false, "",
      "queued transport order " + profile->mission_id + " priority " +
          std::to_string(request->priority));
  if (!admission.success) {
    next_transport_order_sequence_ = previous_order_sequence;
  }
  response->success = admission.success;
  response->mission_id = profile->mission_id;
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::ListStations(const std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>& response) {
  const auto catalog = LoadStations(response);
  if (!catalog.has_value()) {
    return;
  }
  const auto projection = robot_tasks::BuildStationListProjection(*catalog);
  response->success = true;
  response->message = projection.message;
  response->station_ids = projection.station_ids;
  response->frame_ids = projection.frame_ids;
  response->x = projection.x;
  response->y = projection.y;
  response->yaw = projection.yaw;
}

void MissionRunnerNode::ListStationRoutes(const std::shared_ptr<robot_interfaces_mission::srv::ListStationRoutes::Response>& response) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    return;
  }
  const auto projection = robot_tasks::BuildStationRouteListProjection(*catalog);
  response->success = true;
  response->message = projection.message;
  response->from_station = projection.from_station;
  response->to_station = projection.to_station;
  response->distance_m = projection.distance_m;
  response->bidirectional = projection.bidirectional;
  response->enabled = projection.enabled;
}

void MissionRunnerNode::RequestStationConfirmation(
    const std::shared_ptr<robot_interfaces_facility::srv::RequestStationConfirmation::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::RequestStationConfirmation::Response>& response) {
  const auto station_id = SanitizeId(request->station_id);
  const auto action = SanitizeId(request->action.empty() ? "confirm" : request->action);
  auto confirmation_id = SanitizeId(request->confirmation_id);
  if (confirmation_id.empty()) {
    confirmation_id = "station_confirm_" + station_id + "_" + action;
  }
  const auto stations = robot_tasks::LoadStationCatalog(context_.station_file);
  const auto station_known =
      stations.has_value() && robot_tasks::FindStation(*stations, station_id) != nullptr;
  robot_tasks::StationConfirmationRequest workflow_request;
  workflow_request.confirmation_id = confirmation_id;
  workflow_request.station_id = station_id;
  workflow_request.action = action;
  workflow_request.mission_id = SanitizeId(request->mission_id);
  workflow_request.operator_hint = request->operator_hint;
  workflow_request.timeout_sec = request->timeout_sec;
  workflow_request.timeout_policy =
      SanitizeId(request->timeout_policy.empty() ? "manual" : request->timeout_policy);
  workflow_request.created_at_sec = now().seconds();
  workflow_request.station_known = station_known;
  const auto decision = robot_tasks::PlanStationConfirmationRequest(
      workflow_request, station_confirmations_);
  if (decision.mutate_state) {
    station_confirmations_[decision.confirmation_id] = decision.confirmation;
    RecordMissionEventFor(
        decision.event_mission_id, decision.event_state, decision.event_previous_state,
        decision.event_message, decision.event_recoverable);
  }
  response->success = decision.success;
  response->confirmation_id = decision.confirmation_id;
  response->state = decision.state;
  response->message = decision.message;
}

void MissionRunnerNode::GetPendingConfirmations(
    const std::shared_ptr<robot_interfaces_facility::srv::GetPendingConfirmations::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::GetPendingConfirmations::Response>& response)
    const {
  const auto station_filter = SanitizeId(request->station_id_filter);
  const auto projection = robot_tasks::BuildPendingStationConfirmationsProjection(
      station_confirmations_, station_filter);
  response->confirmation_ids = projection.confirmation_ids;
  response->station_ids = projection.station_ids;
  response->actions = projection.actions;
  response->mission_ids = projection.mission_ids;
  response->operator_hints = projection.operator_hints;
  response->states = projection.states;
  response->success = projection.success;
  response->message = projection.message;
}

void MissionRunnerNode::ConfirmStationAction(
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmStationAction::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::ConfirmStationAction::Response>& response) {
  ResolveStationConfirmation(
      SanitizeId(request->confirmation_id), "CONFIRMED",
      SanitizeId(request->operator_id.empty() ? "operator" : request->operator_id),
      request->note.empty() ? "station action confirmed" : request->note, response);
}

void MissionRunnerNode::RejectStationAction(
    const std::shared_ptr<robot_interfaces_facility::srv::RejectStationAction::Request>& request,
    const std::shared_ptr<robot_interfaces_facility::srv::RejectStationAction::Response>& response) {
  ResolveStationConfirmation(
      SanitizeId(request->confirmation_id), "REJECTED",
      SanitizeId(request->operator_id.empty() ? "operator" : request->operator_id),
      request->reason.empty() ? "station action rejected" : request->reason, response);
}

template <typename ResponseT>
void MissionRunnerNode::ResolveStationConfirmation(
    const std::string& confirmation_id, const std::string& state,
    const std::string& operator_id, const std::string& note,
    const std::shared_ptr<ResponseT>& response) {
  const auto decision = ResolveStationConfirmationForRunner(
      confirmation_id, state, operator_id, note);
  response->success = decision.success;
  response->confirmation_id = decision.confirmation_id;
  response->state = decision.state;
  response->message = decision.message;
}

void MissionRunnerNode::ExpireStationConfirmations() {
  const auto current_time = now().seconds();
  for (auto& [confirmation_id, confirmation] : station_confirmations_) {
    if (confirmation.state != "PENDING" || confirmation.timeout_sec <= 0) {
      continue;
    }
    if (current_time - confirmation.created_at_sec < confirmation.timeout_sec) {
      continue;
    }
    ApplyStationConfirmationTimeout(confirmation_id, confirmation);
  }
}

void MissionRunnerNode::ApplyStationConfirmationTimeout(
    const std::string& confirmation_id, StationConfirmation& confirmation) {
  confirmation.confirmation_id = confirmation_id;
  const auto decision =
      robot_tasks::PlanStationConfirmationTimeout(confirmation, now().seconds());
  if (!decision.timed_out) {
    return;
  }
  if (decision.update_created_at) {
    confirmation.created_at_sec = decision.new_created_at_sec;
  }
  if (decision.update_state) {
    confirmation.state = decision.state;
  }
  RecordMissionEventFor(
      decision.event_mission_id, decision.event_state, decision.event_previous_state,
      decision.event_message, decision.event_recoverable);
  if (decision.request_dock_return) {
    RequestDockReturn("station confirmation timeout " + confirmation_id, nullptr);
  }
  if (decision.set_runner_state) {
    SetState(
        decision.runner_state, decision.runner_message, decision.runner_recoverable);
  }
}

void MissionRunnerNode::AddStationConfirmation(
    const std::string& confirmation_id, const std::string& station_id,
    const std::string& action, const std::string& mission_id,
    const std::string& operator_hint) {
  robot_tasks::StationConfirmationRequest workflow_request;
  workflow_request.confirmation_id = confirmation_id;
  workflow_request.station_id = station_id;
  workflow_request.action = action;
  workflow_request.mission_id = mission_id;
  workflow_request.operator_hint = operator_hint;
  workflow_request.created_at_sec = now().seconds();
  workflow_request.station_known = true;
  const auto decision = robot_tasks::PlanStationConfirmationRequest(
      workflow_request, station_confirmations_);
  if (!decision.mutate_state) {
    return;
  }
  station_confirmations_[decision.confirmation_id] = decision.confirmation;
  RecordMissionEventFor(
      decision.event_mission_id, decision.event_state, decision.event_previous_state,
      decision.event_message, decision.event_recoverable);
}

bool MissionRunnerNode::ResolveFulfillmentConfirmation(
    const std::string& confirmation_id, const std::string& state,
    const std::string& operator_id, const std::string& note) {
  const auto decision = ResolveStationConfirmationForRunner(
      confirmation_id, state, operator_id, note);
  return decision.success;
}

robot_tasks::StationConfirmationResolveDecision MissionRunnerNode::ResolveStationConfirmationForRunner(
    const std::string& confirmation_id, const std::string& state,
    const std::string& operator_id, const std::string& note) {
  robot_tasks::StationConfirmationResolveRequest request;
  request.confirmation_id = confirmation_id;
  request.state = state;
  request.operator_id = operator_id;
  request.note = note;
  const auto decision =
      robot_tasks::PlanStationConfirmationResolve(request, station_confirmations_);
  if (decision.mutate_state) {
    station_confirmations_[decision.confirmation_id].state = decision.state;
    RecordMissionEventFor(
        decision.event_mission_id, decision.event_state, decision.event_previous_state,
        decision.event_message, decision.event_recoverable);
  }
  return decision;
}

std::optional<std::vector<std::string>> MissionRunnerNode::QueueFulfillmentStationSequence(
    const std::string& fulfillment_id, const std::vector<std::string>& station_ids,
    const int priority, const bool start_if_idle, std::string* message,
    int* queue_size) {
  if (station_ids.size() < 2U) {
    *message = "fulfillment station sequence requires at least two stations";
    *queue_size = static_cast<int>(mission_queue_.size());
    return std::nullopt;
  }
  auto sequence_request =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>();
  sequence_request->order_id = fulfillment_id;
  sequence_request->station_ids = station_ids;
  sequence_request->priority = priority;
  sequence_request->start_if_idle = start_if_idle;
  sequence_request->preempt_current = false;
  auto sequence_response =
      std::make_shared<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>();
  SubmitStationSequenceTask(sequence_request, sequence_response);
  *message = sequence_response->message;
  *queue_size = sequence_response->queue_size;
  if (!sequence_response->success) {
    return std::nullopt;
  }
  return sequence_response->mission_ids;
}

bool MissionRunnerNode::FulfillmentExists(const std::string& fulfillment_id) const {
  return fulfillment_orders_.find(fulfillment_id) != fulfillment_orders_.end();
}

robot_tasks::FulfillmentSubmitDecision MissionRunnerNode::PlanFulfillmentSubmitForRunner(
    const std::string& fulfillment_id, const std::string& order_type,
    const std::size_t station_count, const bool require_two_stations) const {
  robot_tasks::FulfillmentSubmitRequest request;
  request.fulfillment_id = fulfillment_id;
  request.order_type = order_type;
  request.station_count = station_count;
  request.duplicate = FulfillmentExists(fulfillment_id);
  request.require_two_stations = require_two_stations;
  return robot_tasks::PlanFulfillmentSubmit(request);
}

template <typename ResponseT>
bool MissionRunnerNode::ApplyFulfillmentSubmitDecision(
    const robot_tasks::FulfillmentSubmitDecision& decision, ResponseT* response) const {
  if (decision.success) {
    return true;
  }
  response->success = false;
  response->fulfillment_id = decision.fulfillment_id;
  response->state = decision.state;
  response->queue_size = static_cast<int>(mission_queue_.size());
  response->message = decision.message;
  return false;
}

MissionRunnerNode::FulfillmentOrder* MissionRunnerNode::FindFulfillment(
    const std::string& fulfillment_id, std::string* message) {
  const auto it = fulfillment_orders_.find(fulfillment_id);
  if (it == fulfillment_orders_.end()) {
    *message = "unknown fulfillment order: " + fulfillment_id;
    return nullptr;
  }
  return &it->second;
}

void MissionRunnerNode::SubmitPickingWave(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitPickingWave::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitPickingWave::Response>& response) {
  const auto wave_id = SanitizeId(request->wave_id);
  const auto fulfillment_id = "picking_wave_" + wave_id;
  SubmitFulfillmentOrder(
      fulfillment_id, "picking_wave", SanitizeId(request->sku_id), SanitizeId(request->tote_id),
      SanitizeId(request->pick_station), SanitizeId(request->dropoff_station),
      std::max(1, request->quantity), request->priority, request->start_if_idle,
      response.get());
}

void MissionRunnerNode::SubmitReplenishmentOrder(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitReplenishmentOrder::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitReplenishmentOrder::Response>& response) {
  const auto order_id = SanitizeId(request->order_id);
  const auto fulfillment_id = "replenishment_" + order_id;
  SubmitFulfillmentOrder(
      fulfillment_id, "replenishment", SanitizeId(request->sku_id),
      SanitizeId(request->tote_id), SanitizeId(request->source_station),
      SanitizeId(request->line_station), std::max(1, request->quantity), request->priority,
      request->start_if_idle, response.get());
}

void MissionRunnerNode::SubmitMilkRun(
    const std::shared_ptr<robot_interfaces_business::srv::SubmitMilkRun::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::SubmitMilkRun::Response>& response) {
  const auto run_id = SanitizeId(request->run_id);
  const auto fulfillment_id = "milk_run_" + run_id;
  std::vector<std::string> station_ids;
  station_ids.reserve(request->station_ids.size());
  for (const auto& station_id : request->station_ids) {
    station_ids.push_back(SanitizeId(station_id));
  }
  const auto submit_decision = PlanFulfillmentSubmitForRunner(
      fulfillment_id, "milk_run", station_ids.size(), true);
  if (!ApplyFulfillmentSubmitDecision(submit_decision, response.get())) {
    return;
  }
  std::string message;
  int queue_size = static_cast<int>(mission_queue_.size());
  const auto mission_ids = QueueFulfillmentStationSequence(
      fulfillment_id, station_ids, request->priority, request->start_if_idle, &message,
      &queue_size);
  response->queue_size = queue_size;
  response->fulfillment_id = fulfillment_id;
  if (!mission_ids.has_value()) {
    response->success = false;
    response->state = "REJECTED";
    response->message = message;
    return;
  }
  FulfillmentOrder order;
  order.fulfillment_id = fulfillment_id;
  order.order_type = "milk_run";
  order.tote_id = SanitizeId(request->tote_id);
  order.state = "ROUTE_QUEUED";
  order.pick_station = station_ids.front();
  order.dropoff_station = station_ids.back();
  order.mission_ids = *mission_ids;
  for (const auto& station_id : station_ids) {
    const auto confirmation_id = fulfillment_id + "_" + station_id + "_stop";
    order.confirmation_ids.push_back(confirmation_id);
    AddStationConfirmation(
        confirmation_id, station_id, "milk_run_stop", fulfillment_id,
        "confirm milk run stop for " + order.tote_id);
  }
  fulfillment_orders_[fulfillment_id] = order;
  RecordMissionEventFor(
      fulfillment_id, "FULFILLMENT_ROUTE_QUEUED", "READY",
      "milk run queued with " + std::to_string(station_ids.size()) + " station(s)", true);
  response->success = true;
  response->state = order.state;
  response->mission_ids = order.mission_ids;
  response->message = "milk run queued: " + fulfillment_id;
}

template <typename ResponseT>
void MissionRunnerNode::SubmitFulfillmentOrder(
    const std::string& fulfillment_id, const std::string& order_type,
    const std::string& sku_id, const std::string& tote_id,
    const std::string& pick_station, const std::string& dropoff_station,
    const int quantity, const int priority, const bool start_if_idle, ResponseT* response) {
  const auto submit_decision = PlanFulfillmentSubmitForRunner(
      fulfillment_id, order_type, 2, false);
  if (!ApplyFulfillmentSubmitDecision(submit_decision, response)) {
    return;
  }
  if (pick_station.empty() || dropoff_station.empty()) {
    response->success = false;
    response->fulfillment_id = fulfillment_id;
    response->state = "REJECTED";
    response->queue_size = static_cast<int>(mission_queue_.size());
    response->message = "pick station and dropoff station are required";
    return;
  }
  std::string message;
  int queue_size = static_cast<int>(mission_queue_.size());
  const auto mission_ids = QueueFulfillmentStationSequence(
      fulfillment_id, {pick_station, dropoff_station}, priority, start_if_idle, &message,
      &queue_size);
  response->queue_size = queue_size;
  response->fulfillment_id = fulfillment_id;
  if (!mission_ids.has_value()) {
    response->success = false;
    response->state = "REJECTED";
    response->message = message;
    return;
  }
  FulfillmentOrder order;
  order.fulfillment_id = fulfillment_id;
  order.order_type = order_type;
  order.sku_id = sku_id;
  order.tote_id = tote_id;
  order.state = "AWAITING_PICK";
  order.pick_station = pick_station;
  order.dropoff_station = dropoff_station;
  order.requested_quantity = quantity;
  order.mission_ids = *mission_ids;
  order.confirmation_ids = {fulfillment_id + "_pick", fulfillment_id + "_dropoff"};
  AddStationConfirmation(
      order.confirmation_ids[0], pick_station, "pick_" + sku_id, fulfillment_id,
      "pick " + std::to_string(quantity) + " " + sku_id + " into " + tote_id);
  AddStationConfirmation(
      order.confirmation_ids[1], dropoff_station, "dropoff_" + sku_id, fulfillment_id,
      "drop off " + tote_id + " at " + dropoff_station);
  fulfillment_orders_[fulfillment_id] = order;
  RecordMissionEventFor(
      fulfillment_id, "FULFILLMENT_ROUTE_QUEUED", "READY",
      order_type + " queued from " + pick_station + " to " + dropoff_station, true);
  response->success = true;
  response->state = order.state;
  response->mission_ids = order.mission_ids;
  response->message = order_type + " queued: " + fulfillment_id;
}

void MissionRunnerNode::ConfirmPick(
    const std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ConfirmPick::Response>& response) {
  const auto fulfillment_id = SanitizeId(request->fulfillment_id);
  std::string message;
  auto* order = FindFulfillment(fulfillment_id, &message);
  response->fulfillment_id = fulfillment_id;
  if (order == nullptr) {
    response->success = false;
    response->state = "UNKNOWN";
    response->message = message;
    return;
  }
  const auto decision = robot_tasks::PlanFulfillmentPick(
      robot_tasks::FulfillmentPickRequest{
          fulfillment_id, order->order_type, order->state, order->requested_quantity,
          request->picked_quantity});
  if (!decision.success) {
    response->success = false;
    response->state = decision.state;
    response->message = decision.message;
    return;
  }
  order->picked_quantity = decision.picked_quantity;
  order->short_quantity = decision.short_quantity;
  order->state = decision.state;
  if (decision.resolve_pick_confirmation && !order->confirmation_ids.empty()) {
    ResolveFulfillmentConfirmation(
        order->confirmation_ids[0], "CONFIRMED",
        SanitizeId(request->operator_id.empty() ? "operator" : request->operator_id),
        request->note.empty() ? "pick confirmed" : request->note);
  }
  RecordMissionEventFor(
      fulfillment_id, decision.event_state, decision.event_previous_state,
      decision.event_message, decision.event_recoverable);
  response->success = true;
  response->state = decision.state;
  response->picked_quantity = order->picked_quantity;
  response->short_quantity = order->short_quantity;
  response->message = decision.message;
}

void MissionRunnerNode::ConfirmDropoff(
    const std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ConfirmDropoff::Response>& response) {
  const auto fulfillment_id = SanitizeId(request->fulfillment_id);
  std::string message;
  auto* order = FindFulfillment(fulfillment_id, &message);
  response->fulfillment_id = fulfillment_id;
  if (order == nullptr) {
    response->success = false;
    response->state = "UNKNOWN";
    response->message = message;
    return;
  }
  const auto decision = robot_tasks::PlanFulfillmentDropoff(
      robot_tasks::FulfillmentDropoffRequest{
          fulfillment_id, order->order_type, order->state, order->short_quantity,
          order->confirmation_ids.size()});
  if (!decision.success) {
    response->success = false;
    response->state = decision.state;
    response->message = decision.message;
    return;
  }
  const auto operator_id = SanitizeId(request->operator_id.empty() ? "operator" : request->operator_id);
  const auto note = request->note.empty() ? "dropoff confirmed" : request->note;
  if (decision.resolve_dropoff_confirmation) {
    ResolveFulfillmentConfirmation(order->confirmation_ids[1], "CONFIRMED", operator_id, note);
  } else if (decision.resolve_all_confirmations) {
    for (const auto& confirmation_id : order->confirmation_ids) {
      ResolveFulfillmentConfirmation(confirmation_id, "CONFIRMED", operator_id, note);
    }
  }
  order->state = decision.state;
  RecordMissionEventFor(
      fulfillment_id, decision.event_state, decision.event_previous_state, note,
      decision.event_recoverable);
  response->success = true;
  response->state = decision.state;
  response->message = decision.message;
}

void MissionRunnerNode::ReportShortPick(
    const std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::ReportShortPick::Response>& response) {
  const auto fulfillment_id = SanitizeId(request->fulfillment_id);
  std::string message;
  auto* order = FindFulfillment(fulfillment_id, &message);
  response->fulfillment_id = fulfillment_id;
  if (order == nullptr) {
    response->success = false;
    response->state = "UNKNOWN";
    response->message = message;
    return;
  }
  const auto decision = robot_tasks::PlanFulfillmentShortPick(
      robot_tasks::FulfillmentShortPickRequest{
          fulfillment_id, order->order_type, order->state, order->requested_quantity,
          request->short_quantity});
  if (!decision.success) {
    response->success = false;
    response->state = decision.state;
    response->message = decision.message;
    return;
  }
  order->short_quantity = decision.short_quantity;
  order->picked_quantity = decision.picked_quantity;
  order->state = decision.state;
  const auto operator_id = SanitizeId(request->operator_id.empty() ? "operator" : request->operator_id);
  RecordMissionEventFor(
      fulfillment_id, decision.event_state, decision.event_previous_state,
      "short pick " + std::to_string(order->short_quantity) + " reported by " +
          operator_id + ": " + request->reason,
      decision.event_recoverable);
  response->success = true;
  response->state = decision.state;
  response->short_quantity = order->short_quantity;
  response->message = decision.message;
}

void MissionRunnerNode::GetOrderFulfillmentStatus(
    const std::shared_ptr<robot_interfaces_business::srv::GetOrderFulfillmentStatus::Request>& request,
    const std::shared_ptr<robot_interfaces_business::srv::GetOrderFulfillmentStatus::Response>& response) {
  const auto fulfillment_id = SanitizeId(request->fulfillment_id);
  std::string message;
  const auto* order = FindFulfillment(fulfillment_id, &message);
  response->fulfillment_id = fulfillment_id;
  if (order == nullptr) {
    response->success = false;
    response->message = message;
    return;
  }
  const auto projection = robot_tasks::BuildFulfillmentStatusProjection(*order);
  response->success = projection.success;
  response->message = projection.message;
  response->order_type = projection.order_type;
  response->sku_id = projection.sku_id;
  response->tote_id = projection.tote_id;
  response->state = projection.state;
  response->pick_station = projection.pick_station;
  response->dropoff_station = projection.dropoff_station;
  response->requested_quantity = projection.requested_quantity;
  response->picked_quantity = projection.picked_quantity;
  response->short_quantity = projection.short_quantity;
  response->mission_ids = projection.mission_ids;
  response->confirmation_ids = projection.confirmation_ids;
}

void MissionRunnerNode::SubmitStationTransportOrder(
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>& response) {
  if (HealthDispatchBlocked()) {
    response->success = false;
    response->message = "new station transport dispatch paused by /system_health/speed_cap";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto previous_order_sequence = next_station_order_sequence_;
  auto profile = CreateStationTransportOrderProfile(*request, response);
  if (!profile.has_value()) {
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  if (MissionIdActiveOrQueued(profile->mission_id)) {
    const auto duplicate_gate = robot_tasks::PlanStationTransportSubmitGate(
        robot_tasks::StationTransportSubmitGateRequest{profile->mission_id, true});
    response->success = false;
    response->mission_id = duplicate_gate.mission_id;
    response->message = duplicate_gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    const auto gate = robot_tasks::PlanStationTransportSubmitGate(
        robot_tasks::StationTransportSubmitGateRequest{
            profile->mission_id, false, false});
    response->success = false;
    response->mission_id = profile->mission_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto preflight = ValidateStationMissionForQueue(
      *profile, *catalog, request->pickup_station, request->dropoff_station);
  const auto route_path =
      robot_tasks::FindRoutePath(*catalog, request->pickup_station, request->dropoff_station);
  const auto gate = robot_tasks::PlanStationTransportSubmitGate(
      robot_tasks::StationTransportSubmitGateRequest{
          profile->mission_id, false, true, preflight,
          route_path, context_.traffic_intersection_locks_enabled});
  if (!gate.accepted) {
    response->success = false;
    response->mission_id = gate.mission_id;
    response->message = gate.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  if (payload_loaded_) {
    response->success = false;
    response->mission_id = profile->mission_id;
    response->message =
        "station transport pickup requires an empty robot payload";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  std::string station_pair_message;
  const auto stations = robot_tasks::ResolveStationPair(
      *catalog, request->pickup_station, request->dropoff_station,
      &station_pair_message);
  if (!stations.has_value()) {
    response->success = false;
    response->mission_id = profile->mission_id;
    response->message = station_pair_message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  // whole_route（旧行为）：入队时锁整条路径，拿不到就拒绝。
  // rolling：入队只校验路径存在（上面的 gate），不锁；执行时按边申请。
  const bool whole_route = !traffic_service_->Rolling();
  robot_tasks::TrafficLockState previous_lock_state;
  if (whole_route) {
    previous_lock_state = static_cast<const robot_tasks::TrafficLockState&>(context_);
    std::string route_lock_message;
    // M3：占用者统一为车辆号，按任务号记录这张工单锁了哪些资源。
    if (!traffic_service_->ReserveRouteLocksForMission(
            profile->mission_id, robot_id_, gate.route_lock_ids, &route_lock_message)) {
      response->success = false;
      response->mission_id = profile->mission_id;
      response->message = "station transport route lock rejected: " + route_lock_message;
      response->queue_size = static_cast<int>(mission_queue_.size());
      return;
    }
  }

  StationTransportExecutionRecord execution;
  execution.priority = request->priority;
  execution.state.mission_id = profile->mission_id;
  execution.state.pickup_station_id = stations->pickup.id;
  execution.state.dropoff_station_id = stations->dropoff.id;
  execution.pickup_profile =
      robot_tasks::BuildStationWaypointProfile(profile->mission_id, stations->pickup);
  execution.dropoff_profile =
      robot_tasks::BuildStationWaypointProfile(profile->mission_id, stations->dropoff);
  for (auto* target_profile : {&execution.pickup_profile, &execution.dropoff_profile}) {
    target_profile->workflow_order_id = pending_workflow_order_id_;
    target_profile->batch_id = pending_batch_id_;
    target_profile->order_id = pending_order_id_.empty() ? SanitizeId(request->order_id) : pending_order_id_;
  }
  auto previous_execution = station_transport_executions_.extract(profile->mission_id);
  station_transport_executions_[profile->mission_id] = execution;

  const auto admission = AdmitQueuedMission(
      QueuedMission{
          execution.pickup_profile, "station_transport_order:" + profile->mission_id,
          request->priority,
          0},
      request->start_if_idle, request->preempt_current,
      "preempting active mission for station order " + profile->mission_id,
      "queued station transport order " + profile->mission_id + " priority " +
          std::to_string(request->priority));
  response->success = admission.success;
  response->mission_id = profile->mission_id;
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  if (!admission.success) {
    station_transport_executions_.erase(profile->mission_id);
    if (previous_execution) {
      station_transport_executions_.insert(std::move(previous_execution));
    }
    if (whole_route) {
      std::string rollback_error;
      if (!traffic_service_->RollbackMissionRouteReservation(
              std::move(previous_lock_state), &rollback_error)) {
        response->message += "; route lock rollback failed: " + rollback_error;
      }
    }
    next_station_order_sequence_ = previous_order_sequence;
  }
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::SubmitStationOrderBatch(
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationOrderBatch::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationOrderBatch::Response>& response) {
  if (HealthDispatchBlocked()) {
    response->success = false;
    response->message = "new station order batch paused by /system_health/speed_cap";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  std::vector<std::string> sanitized_order_ids;
  sanitized_order_ids.reserve(request->order_ids.size());
  for (const auto& order_id : request->order_ids) {
    sanitized_order_ids.push_back(SanitizeId(order_id));
  }

  robot_tasks::StationOrderBatchSubmitRequest plan_request;
  plan_request.batch_id = SanitizeId(request->batch_id);
  plan_request.original_order_ids = request->order_ids;
  plan_request.sanitized_order_ids = sanitized_order_ids;
  plan_request.pickup_station_ids = request->pickup_station_ids;
  plan_request.dropoff_station_ids = request->dropoff_station_ids;
  plan_request.priority = request->priority;
  plan_request.start_if_idle = request->start_if_idle;
  plan_request.preempt_current = request->preempt_current;
  plan_request.continue_on_error = request->continue_on_error;
  const auto plan = robot_tasks::PlanStationOrderBatchSubmit(plan_request);
  if (!plan.accepted) {
    response->success = false;
    response->message = plan.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  struct ScopedBatchOwnership {
    std::string& batch_slot;
    std::string& order_slot;
    std::string prev_batch;
    std::string prev_order;
    ScopedBatchOwnership(
        std::string& batch_target, std::string& order_target,
        std::string batch_val, std::string order_val)
        : batch_slot(batch_target),
          order_slot(order_target),
          prev_batch(std::move(batch_target)),
          prev_order(std::move(order_target)) {
      batch_slot = std::move(batch_val);
      order_slot = std::move(order_val);
    }
    ~ScopedBatchOwnership() {
      batch_slot = std::move(prev_batch);
      order_slot = std::move(prev_order);
    }
  };

  for (const auto& item : plan.items) {
    if (!item.accepted) {
      response->rejected_order_ids.push_back(item.reject_order_id);
      response->rejected_messages.push_back(item.reject_message);
      continue;
    }
    const ScopedBatchOwnership batch_scope(
        pending_batch_id_, pending_order_id_, plan_request.batch_id, item.order_id);
    auto station_request =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Request>();
    station_request->order_id = item.station_order_id;
    station_request->pickup_station = item.pickup_station;
    station_request->dropoff_station = item.dropoff_station;
    station_request->priority = item.priority;
    station_request->start_if_idle = item.start_if_idle;
    station_request->preempt_current = item.preempt_current;

    auto station_response =
        std::make_shared<robot_interfaces_mission::srv::SubmitStationTransportOrder::Response>();
    SubmitStationTransportOrder(station_request, station_response);
    response->queue_size = station_response->queue_size;
    if (station_response->success) {
      response->mission_ids.push_back(station_response->mission_id);
      continue;
    }
    response->rejected_order_ids.push_back(item.order_id);
    response->rejected_messages.push_back(station_response->message);
    if (!request->continue_on_error) {
      break;
    }
  }

  response->accepted_count = static_cast<int>(response->mission_ids.size());
  response->rejected_count = static_cast<int>(response->rejected_order_ids.size());
  response->queue_size = static_cast<int>(mission_queue_.size());
  const auto summary = robot_tasks::PlanStationOrderBatchSubmitSummary(
      plan_request.batch_id, request->continue_on_error, response->accepted_count,
      response->rejected_count);
  response->success = summary.success;
  response->message = summary.message;
}

void MissionRunnerNode::CancelStationOrderBatch(
    const std::shared_ptr<robot_interfaces_mission::srv::CancelStationOrderBatch::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::CancelStationOrderBatch::Response>& response) {
  const auto batch_id = SanitizeId(request->batch_id);
  if (batch_id.empty()) {
    response->success = false;
    response->message = "batch_id is empty";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  robot_tasks::StationOrderBatchCancelRequest cancel_request;
  cancel_request.queue = mission_queue_;
  cancel_request.batch_id = batch_id;
  cancel_request.cancel_active = request->cancel_active;
  cancel_request.mission_active = RunnerBusy();
  cancel_request.active_mission_id = ActiveMissionId();
  if (profile_.has_value()) {
    cancel_request.active_batch_id = profile_->batch_id;
    cancel_request.active_ownership_ambiguous = profile_->ownership_ambiguous;
  }
  const auto decision = robot_tasks::PlanStationOrderBatchCancel(cancel_request);
  const auto result = CommitMissionCancellation(decision.remaining_queue,
      decision.active_cancel_requested, "station order batch cancellation requested for " + batch_id, decision.release_mission_ids);
  if (!result) {
    response->success = false;
    response->message = result.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  response->canceled_mission_ids = decision.canceled_mission_ids;
  response->active_cancel_requested = decision.active_cancel_requested;

  response->queue_size = decision.queue_size;
  response->success = decision.success;
  response->message = decision.message;
  if (decision.set_state) {
    SetState(decision.state, decision.state_message, decision.state_recoverable);
  }
}

void MissionRunnerNode::EstimateStationTransport(
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationTransport::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationTransport::Response>& response) {
  auto profile = CreateStationEstimateProfile(*request, response);
  if (!profile.has_value()) {
    return;
  }
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    return;
  }
  FillStationEstimateResponse(
      *profile, *catalog, request->pickup_station, request->dropoff_station,
      request->nominal_speed_mps, request->battery_voltage, response.get());
}

void MissionRunnerNode::SubmitStationSequenceTask(
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationSequenceTask::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::SubmitStationSequenceTask::Response>& response) {
  if (HealthDispatchBlocked()) {
    response->success = false;
    response->message = "new station sequence task paused by /system_health/speed_cap";
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  std::string message;
  const auto previous_order_sequence = next_station_sequence_order_sequence_;
  const auto profiles = BuildStationSequenceProfiles(*request, *catalog, &message);
  if (!profiles.has_value()) {
    response->success = false;
    response->message = message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  const auto conflict =
      robot_tasks::CheckStationSequenceConflicts(*profiles, ActiveOrQueuedMissionIds());
  if (!conflict.accepted) {
    response->success = false;
    response->message = conflict.message;
    response->queue_size = static_cast<int>(mission_queue_.size());
    return;
  }

  for (const auto& leg : *profiles) {
    const auto preflight =
        ValidateStationMissionForQueue(leg.profile, *catalog, leg.pickup_id, leg.dropoff_id);
    const auto admission =
        robot_tasks::CheckStationSequenceLegPreflight(leg, preflight);
    if (!admission.accepted) {
      response->success = false;
      response->message = admission.message;
      response->queue_size = static_cast<int>(mission_queue_.size());
      return;
    }
  }

  auto queued_missions = robot_tasks::BuildStationSequenceQueuedMissions(
      *profiles, request->priority, 0);
  const auto sequence_order_id = SanitizeId(request->order_id);
  for (auto& queued : queued_missions) {
    if (queued.profile.workflow_order_id.empty()) {
      queued.profile.workflow_order_id =
          !pending_workflow_order_id_.empty() ? pending_workflow_order_id_ : sequence_order_id;
    }
  }
  const auto admission = AdmitQueuedMissions(
      queued_missions, request->start_if_idle, request->preempt_current,
      "preempting active mission for station sequence " + SanitizeId(request->order_id),
      robot_tasks::BuildStationSequenceQueuedMessage(queued_missions.size()));
  response->success = admission.success;
  if (admission.success) {
    response->mission_ids = robot_tasks::StationSequenceMissionIds(*profiles);
    response->queued_count = static_cast<int>(queued_missions.size());
  } else {
    next_station_sequence_order_sequence_ = previous_order_sequence;
  }
  response->queue_size = admission.queue_size;
  response->message = admission.message;
  ApplyMissionQueueAdmissionState(admission);
}

void MissionRunnerNode::EstimateStationSequence(
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationSequence::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::EstimateStationSequence::Response>& response) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    return;
  }

  std::string message;
  const auto profile = BuildStationSequenceEstimateProfile(*request, *catalog, &message);
  if (!profile.has_value()) {
    response->success = false;
    response->message = message;
    return;
  }
  FillStationSequenceEstimateResponse(
      *profile, *catalog, request->station_ids, request->nominal_speed_mps,
      request->battery_voltage, response.get());
}

template <typename ResponseT>
void MissionRunnerNode::FillEstimateResponse(
    const robot_tasks::MissionProfile& profile, const double requested_speed_mps,
    const double requested_battery_voltage, ResponseT* response) const {
  const robot_navigation::ZoneCatalog zone_catalog(preflight_zones_file_);
  const auto path_distance_m = PreferredPathDistanceOverride(profile, std::nullopt);
  const auto preflight = robot_tasks::ValidateMissionPreflight(
      profile, zone_catalog, MakePreflightConfig(requested_speed_mps, requested_battery_voltage),
      path_distance_m);
  FillEstimateFields(
      profile, preflight, response,
      path_distance_m.has_value() ? "estimated mission cost using Nav2 path length"
                                  : "estimated mission cost");
}

template <typename ResponseT>
void MissionRunnerNode::FillStationEstimateResponse(
    const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
    const std::string& pickup_station, const std::string& dropoff_station,
    const double requested_speed_mps, const double requested_battery_voltage,
    ResponseT* response) const {
  const robot_navigation::ZoneCatalog zone_catalog(preflight_zones_file_);
  const auto path_distance_m = TryComputeNav2PathDistance(profile);
  const auto preflight = robot_tasks::ValidateStationTransportPreflight(
      profile, catalog, pickup_station, dropoff_station, zone_catalog,
      MakePreflightConfig(requested_speed_mps, requested_battery_voltage), path_distance_m);
  FillEstimateFields(
      profile, preflight, response,
      path_distance_m.has_value() ? "estimated station transport Nav2 path cost"
                                  : "estimated station transport route cost");
}

template <typename ResponseT>
void MissionRunnerNode::FillStationSequenceEstimateResponse(
    const robot_tasks::MissionProfile& profile, const robot_tasks::StationCatalog& catalog,
    const std::vector<std::string>& station_ids, const double requested_speed_mps,
    const double requested_battery_voltage, ResponseT* response) const {
  const robot_navigation::ZoneCatalog zone_catalog(preflight_zones_file_);
  auto config = MakePreflightConfig(requested_speed_mps, requested_battery_voltage);
  robot_tasks::MissionPreflightResult preflight;
  preflight.allowed = true;
  preflight.message = "station sequence accepted";
  double total_route_distance_m = 0.0;

  for (std::size_t index = 1; index < station_ids.size(); ++index) {
    const auto route_distance =
        robot_tasks::EstimateRouteDistance(catalog, station_ids[index - 1], station_ids[index]);
    if (!route_distance.has_value()) {
      preflight.allowed = false;
      preflight.message =
          "no enabled station route from " + station_ids[index - 1] + " to " + station_ids[index];
      break;
    }
    total_route_distance_m += *route_distance;
  }
  const auto path_distance_m = TryComputeNav2PathDistance(profile);
  const double effective_distance_m =
      path_distance_m.has_value() ? *path_distance_m : total_route_distance_m;
  preflight.cost = robot_tasks::EstimateDistanceCost(
      effective_distance_m, static_cast<int>(profile.waypoints.size()),
      config.nominal_speed_mps, config.battery_voltage, config.battery_drop_per_meter,
      config.minimum_battery_voltage,
      path_distance_m.has_value() ? "planned_path" : "station_route_graph");
  if (preflight.allowed) {
    const auto zone_preflight =
        robot_tasks::ValidateMissionPreflight(profile, zone_catalog, config, effective_distance_m);
    if (!zone_preflight.allowed) {
      preflight.allowed = false;
      preflight.message = zone_preflight.message;
    }
    preflight.cost = zone_preflight.cost;
  }
  FillEstimateFields(
      profile, preflight, response,
      path_distance_m.has_value() ? "estimated station sequence Nav2 path cost"
                                  : "estimated station sequence route cost");
}

std::optional<double> MissionRunnerNode::PreferredPathDistanceOverride(
    const robot_tasks::MissionProfile& profile,
    const std::optional<double> fallback_distance_m) const {
  const auto nav2_distance_m = TryComputeNav2PathDistance(profile);
  if (nav2_distance_m.has_value()) {
    return nav2_distance_m;
  }
  return fallback_distance_m;
}

std::string MissionRunnerNode::BuildNav2PathCacheKey(
    const std::string& frame_id, const std::string& planner_id,
    const robot_tasks::MissionWaypoint& start, const robot_tasks::MissionWaypoint& goal) {
  const auto quantize_cm = [](const double meters) -> long long {
    return std::llround(meters * 100.0);
  };
  return (frame_id.empty() ? "map" : frame_id) + "|" + planner_id + "|" +
         std::to_string(quantize_cm(start.x)) + "," + std::to_string(quantize_cm(start.y)) +
         "->" + std::to_string(quantize_cm(goal.x)) + "," + std::to_string(quantize_cm(goal.y));
}

void MissionRunnerNode::StoreNav2PathCacheLocked(
    const std::string& key, const double distance_m,
    const std::chrono::steady_clock::time_point now) const {
  if (estimate_nav2_cache_ttl_ms_ <= 0 || estimate_nav2_cache_max_entries_ <= 0) {
    return;
  }
  const auto max_entries = static_cast<std::size_t>(estimate_nav2_cache_max_entries_);
  for (auto it = nav2_path_cache_.begin(); it != nav2_path_cache_.end();) {
    if (it->second.expires_at <= now) {
      it = nav2_path_cache_.erase(it);
    } else {
      ++it;
    }
  }
  if (nav2_path_cache_.find(key) == nav2_path_cache_.end() &&
      nav2_path_cache_.size() >= max_entries) {
    auto oldest = nav2_path_cache_.begin();
    for (auto it = nav2_path_cache_.begin(); it != nav2_path_cache_.end(); ++it) {
      if (it->second.expires_at < oldest->second.expires_at) {
        oldest = it;
      }
    }
    if (oldest != nav2_path_cache_.end()) {
      nav2_path_cache_.erase(oldest);
    }
  }
  nav2_path_cache_[key] = Nav2PathCacheEntry{
      distance_m, now + std::chrono::milliseconds(estimate_nav2_cache_ttl_ms_)};
}

std::optional<double> MissionRunnerNode::TryComputeNav2PathDistance(
    const robot_tasks::MissionProfile& profile) const {
  if (!estimate_use_nav2_path_ || profile.waypoints.size() < 2 || !nav2_path_node_ ||
      !nav2_path_client_) {
    return std::nullopt;
  }

  std::lock_guard<std::mutex> lock(nav2_path_mutex_);
  const auto start_clock = std::chrono::steady_clock::now();
  const bool cache_enabled =
      estimate_nav2_cache_ttl_ms_ > 0 && estimate_nav2_cache_max_entries_ > 0;

  std::vector<std::string> segment_keys;
  segment_keys.reserve(profile.waypoints.size() - 1);
  double cached_total_m = 0.0;
  bool all_cached = cache_enabled;
  for (std::size_t index = 1; index < profile.waypoints.size(); ++index) {
    const auto key = BuildNav2PathCacheKey(
        profile.frame_id, estimate_nav2_planner_id_, profile.waypoints[index - 1],
        profile.waypoints[index]);
    segment_keys.push_back(key);
    if (all_cached) {
      const auto it = nav2_path_cache_.find(key);
      if (it != nav2_path_cache_.end() && it->second.expires_at > start_clock) {
        cached_total_m += it->second.distance_m;
      } else {
        all_cached = false;
      }
    }
  }
  if (all_cached) {
    return cached_total_m;
  }

  const auto total_timeout =
      std::chrono::milliseconds(std::max(1, estimate_nav2_total_timeout_ms_));
  const auto deadline = start_clock + total_timeout;
  const auto remaining_budget = [&deadline]() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        deadline - std::chrono::steady_clock::now());
  };

  const auto server_timeout =
      std::chrono::milliseconds(std::max(0, estimate_nav2_server_timeout_ms_));
  const auto server_wait = std::min(server_timeout, std::max(0ms, remaining_budget()));
  if (!nav2_path_client_->wait_for_action_server(server_wait)) {
    return std::nullopt;
  }

  rclcpp::executors::SingleThreadedExecutor executor;
  executor.add_node(nav2_path_node_);
  const auto result_timeout =
      std::chrono::milliseconds(std::max(1, estimate_nav2_result_timeout_ms_));
  double total_distance_m = 0.0;
  for (std::size_t index = 1; index < profile.waypoints.size(); ++index) {
    const auto& cache_key = segment_keys[index - 1];
    const auto segment_now = std::chrono::steady_clock::now();
    if (cache_enabled) {
      const auto it = nav2_path_cache_.find(cache_key);
      if (it != nav2_path_cache_.end() && it->second.expires_at > segment_now) {
        total_distance_m += it->second.distance_m;
        continue;
      }
    }

    const auto remaining_before_send = remaining_budget();
    if (remaining_before_send <= 0ms) {
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }

    const auto stamp = nav2_path_node_->now();
    ComputePathToPose::Goal goal;
    goal.start = PoseStampedFromWaypoint(profile.waypoints[index - 1], profile.frame_id, stamp);
    goal.goal = PoseStampedFromWaypoint(profile.waypoints[index], profile.frame_id, stamp);
    goal.planner_id = estimate_nav2_planner_id_;
    goal.use_start = true;

    auto goal_future = nav2_path_client_->async_send_goal(goal);
    if (executor.spin_until_future_complete(
            goal_future, std::min(result_timeout, remaining_before_send)) !=
        rclcpp::FutureReturnCode::SUCCESS) {
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }
    auto goal_handle = goal_future.get();
    if (!goal_handle) {
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }

    const auto remaining_before_result = remaining_budget();
    if (remaining_before_result <= 0ms) {
      nav2_path_client_->async_cancel_goal(goal_handle);
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }

    auto result_future = nav2_path_client_->async_get_result(goal_handle);
    if (executor.spin_until_future_complete(
            result_future, std::min(result_timeout, remaining_before_result)) !=
        rclcpp::FutureReturnCode::SUCCESS) {
      nav2_path_client_->async_cancel_goal(goal_handle);
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }

    const auto wrapped = result_future.get();
    if (wrapped.code != rclcpp_action::ResultCode::SUCCEEDED || wrapped.result == nullptr ||
        wrapped.result->error_code != ComputePathToPose::Result::NONE) {
      executor.remove_node(nav2_path_node_);
      return std::nullopt;
    }
    const double segment_distance_m = PathLength(wrapped.result->path);
    StoreNav2PathCacheLocked(cache_key, segment_distance_m, std::chrono::steady_clock::now());
    total_distance_m += segment_distance_m;
  }
  executor.remove_node(nav2_path_node_);
  return total_distance_m;
}

double MissionRunnerNode::RequestedOrDefaultSpeed(const double requested_speed_mps) const {
  return requested_speed_mps > 0.0 ? requested_speed_mps : estimate_nominal_speed_mps_;
}

double MissionRunnerNode::RequestedOrDefaultBattery(const double requested_battery_voltage) const {
  return requested_battery_voltage > 0.0 ? requested_battery_voltage : dock_low_battery_voltage_ + 2.0;
}

template <typename ResponseT>
void MissionRunnerNode::FillEstimateFields(
    const robot_tasks::MissionProfile& profile,
    const robot_tasks::MissionPreflightResult& preflight, ResponseT* response,
    const std::string& accepted_message) const {
  response->success = true;
  response->message =
      preflight.allowed ? accepted_message : accepted_message + "; preflight rejected: " + preflight.message;
  response->mission_id = profile.mission_id;
  response->waypoint_count = preflight.cost.waypoint_count;
  response->distance_m = preflight.cost.distance_m;
  response->eta_sec = preflight.cost.eta_sec;
  response->battery_drop_v = preflight.cost.battery_drop_v;
  response->projected_battery_voltage = preflight.cost.projected_battery_voltage;
  response->battery_sufficient = preflight.cost.battery_sufficient;
}

std::optional<robot_tasks::StationCatalog> MissionRunnerNode::LoadStations(
    const std::shared_ptr<robot_interfaces_mission::srv::ListStations::Response>& response) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    if (response != nullptr) {
      response->success = false;
      response->message = "failed to load station catalog: " + context_.station_file;
    }
    return std::nullopt;
  }
  return catalog;
}

template <typename RequestT, typename ResponseT>
std::optional<robot_tasks::MissionProfile> MissionRunnerNode::CreateStationTransportOrderProfile(
    const RequestT& request,
    const std::shared_ptr<ResponseT>& response) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    return std::nullopt;
  }

  std::string message;
  const auto stations = robot_tasks::ResolveStationPair(
      *catalog, request.pickup_station, request.dropoff_station, &message);
  if (!stations.has_value()) {
    response->success = false;
    response->message = message;
    return std::nullopt;
  }

  const auto sanitized_order_id = SanitizeId(request.order_id);
  std::string mission_id;
  if (sanitized_order_id.empty()) {
    mission_id = "station_order_" + std::to_string(next_station_order_sequence_++);
  } else {
    mission_id = "station_order_" + sanitized_order_id;
  }
  auto profile = robot_tasks::BuildTwoWaypointProfile(
      mission_id, stations->pickup.frame_id, stations->pickup.x, stations->pickup.y,
      stations->pickup.yaw, stations->dropoff.x, stations->dropoff.y, stations->dropoff.yaw);

  if (!robot_tasks::ValidateMissionProfile(profile, &message)) {
    response->success = false;
    response->mission_id = profile.mission_id;
    response->message = "invalid station transport mission: " + message;
    return std::nullopt;
  }
  return profile;
}

template <typename RequestT, typename ResponseT>
std::optional<robot_tasks::MissionProfile> MissionRunnerNode::CreateStationEstimateProfile(
    const RequestT& request,
    const std::shared_ptr<ResponseT>& response) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    return std::nullopt;
  }

  std::string message;
  const auto stations = robot_tasks::ResolveStationPair(
      *catalog, request.pickup_station, request.dropoff_station, &message);
  if (!stations.has_value()) {
    response->success = false;
    response->message = message;
    return std::nullopt;
  }

  return robot_tasks::BuildTwoWaypointProfile(
      "estimate_" + SanitizeId(request.pickup_station) + "_to_" +
          SanitizeId(request.dropoff_station),
      stations->pickup.frame_id, stations->pickup.x, stations->pickup.y, stations->pickup.yaw,
      stations->dropoff.x, stations->dropoff.y, stations->dropoff.yaw);
}

template <typename RequestT>
std::optional<std::vector<robot_tasks::StationSequenceLeg>> MissionRunnerNode::BuildStationSequenceProfiles(
    const RequestT& request,
    const robot_tasks::StationCatalog& catalog, std::string* message) {
  const auto order_id = SanitizeId(request.order_id);
  const auto base_id = order_id.empty()
                           ? "station_sequence_" +
                                 std::to_string(next_station_sequence_order_sequence_++)
                           : "station_sequence_" + order_id;
  return robot_tasks::BuildStationSequenceProfiles(catalog, request.station_ids, base_id, message);
}

template <typename RequestT>
std::optional<robot_tasks::MissionProfile> MissionRunnerNode::BuildStationSequenceEstimateProfile(
    const RequestT& request,
    const robot_tasks::StationCatalog& catalog, std::string* message) const {
  return robot_tasks::BuildStationSequenceEstimateProfile(catalog, request.station_ids, message);
}

template <typename RequestT, typename ResponseT>
std::optional<robot_tasks::MissionProfile> MissionRunnerNode::CreateTransportOrderProfile(
    const RequestT& request,
    const std::shared_ptr<ResponseT>& response) {
  if (!std::isfinite(request.pickup_x) || !std::isfinite(request.pickup_y) ||
      !std::isfinite(request.pickup_yaw) || !std::isfinite(request.dropoff_x) ||
      !std::isfinite(request.dropoff_y) || !std::isfinite(request.dropoff_yaw)) {
    response->success = false;
    response->message = "transport order contains non-finite waypoint values";
    return std::nullopt;
  }

  robot_tasks::MissionProfile profile;
  const auto sanitized_order_id = SanitizeId(request.order_id);
  if (sanitized_order_id.empty()) {
    profile.mission_id = "transport_order_" + std::to_string(next_transport_order_sequence_++);
  } else {
    profile.mission_id = "transport_order_" + sanitized_order_id;
  }
  profile = robot_tasks::BuildTwoWaypointProfile(
      profile.mission_id, request.frame_id.empty() ? "map" : request.frame_id, request.pickup_x,
      request.pickup_y, request.pickup_yaw, request.dropoff_x, request.dropoff_y,
      request.dropoff_yaw);

  std::string message;
  if (!robot_tasks::ValidateMissionProfile(profile, &message)) {
    response->success = false;
    response->mission_id = profile.mission_id;
    response->message = "invalid transport order mission: " + message;
    return std::nullopt;
  }
  return profile;
}

bool MissionRunnerNode::MatchesActiveStationTransportContext(
    const StationTransportDispatchContext& context) const {
  if (context.mission_id.empty() ||
      context.mission_id != active_station_transport_id_) {
    return false;
  }
  const auto it = station_transport_executions_.find(context.mission_id);
  return it != station_transport_executions_.end() &&
         it->second.state.active_leg == context.leg &&
         it->second.state.dispatch_token == context.dispatch_token;
}

void MissionRunnerNode::ApplyStationTransportPostActions(const bool mission_succeeded) {
  robot_tasks::MissionResultWorkflowDecision result;
  result.mission_succeeded = mission_succeeded;
  ApplyMissionResultPostActions(result, false, LoadDockProfile(nullptr));
}

void MissionRunnerNode::FinishStationTransportTerminal(
    const std::string& mission_id, const std::string& state,
    const std::string& message, const bool mission_succeeded) {
  if (traffic_service_->Rolling()) {
    // 车停在哪就继续占着哪个路口，其余（排队、身后的路段）全部放掉。
    traffic_service_->WithdrawRouteWaits(robot_id_);
    ReleaseRobotRouteExceptCurrent();
  }
  active_station_transport_id_.clear();
  cancellation_requested_ = false;
  paused_.Reset();
  current_goal_handle_.reset();
  mission_active_ = false;
  SetState(state, message, true);
  station_transport_executions_.erase(mission_id);
  ApplyStationTransportPostActions(mission_succeeded);
}

void MissionRunnerNode::CompleteStationTransportSuccess(
    const std::string& mission_id, const std::string& message) {
  ReleaseAllResourcesForMission(mission_id);
  FinishStationTransportTerminal(mission_id, "FINISHED", message, true);
}

void MissionRunnerNode::HandleStationTransportNavigationResult(
    const StationTransportDispatchContext& context, const bool succeeded,
    const bool canceled, const std::string& result_message) {
  if (!MatchesActiveStationTransportContext(context)) {
    RCLCPP_WARN(
        get_logger(), "ignoring stale station transport result for %s leg %s token %llu",
        context.mission_id.c_str(),
        robot_tasks::StationTransportLegName(context.leg),
        static_cast<unsigned long long>(context.dispatch_token));
    return;
  }

  auto it = station_transport_executions_.find(context.mission_id);
  const auto transition = robot_tasks::PlanStationTransportNavigationResult(
      it->second.state, context.leg, context.dispatch_token, succeeded, canceled);
  if (!transition.accepted) {
    RCLCPP_WARN(
        get_logger(), "station transport result rejected: %s",
        transition.message.c_str());
    return;
  }

  it->second.state = transition.next_state;
  mission_active_ = false;
  paused_.Reset();
  current_goal_handle_.reset();
  cancellation_requested_ = false;

  const std::string message =
      result_message.empty() ? transition.message : result_message;
  if (transition.release_resources) {
    ReleaseAllResourcesForMission(context.mission_id);
  }

  switch (transition.next_state.phase) {
    case robot_tasks::StationTransportPhase::kWaitLoad:
      SetState(
          "WAIT_LOAD",
          "arrived at pickup station " +
              transition.next_state.pickup_station_id +
              "; waiting for load confirmation",
          true);
      return;
    case robot_tasks::StationTransportPhase::kWaitUnload:
      SetState(
          "WAIT_UNLOAD",
          "arrived at dropoff station " +
              transition.next_state.dropoff_station_id +
              "; waiting for unload confirmation",
          true);
      return;
    case robot_tasks::StationTransportPhase::kNeedsOperator:
      SetState("NEEDS_OPERATOR", message, false);
      return;
    case robot_tasks::StationTransportPhase::kFailed:
      FinishStationTransportTerminal(
          context.mission_id, "FAILED", message, false);
      return;
    case robot_tasks::StationTransportPhase::kCanceled:
      FinishStationTransportTerminal(
          context.mission_id, "CANCELED", message, false);
      return;
    default:
      SetState("ERROR", "unexpected station transport navigation result", false);
      return;
  }
}

void MissionRunnerNode::SendStationTransportGoal(
    const NavigateSequence::Goal& goal,
    const StationTransportDispatchContext& context,
    StationTransportResultHandler on_result) {
  if (!on_result) {
    on_result = [this, context](
                    const bool succeeded, const bool canceled, const std::string& message) {
      HandleStationTransportNavigationResult(context, succeeded, canceled, message);
    };
  }
  if (action_lifecycle_ && action_lifecycle_->HasControlledWait("navigate_sequence")) {
    if (motion_epoch_sync_) {
      motion_epoch_sync_->Seal(true);
    }
    on_result(false, false, "previous navigation goal cancellation still pending");
    return;
  }
  const auto navigation_generation = ++navigation_generation_;
  ++motion_epoch_;
  const auto lifecycle_token = action_lifecycle_->StartRequest("navigate_sequence");
  auto options = rclcpp_action::Client<NavigateSequence>::SendGoalOptions();
  options.goal_response_callback =
      [this, context, on_result, navigation_generation, lifecycle_token](
          GoalHandleNavigateSequence::SharedPtr goal_handle) {
        action_lifecycle_->OnGoalResponse("navigate_sequence", lifecycle_token, goal_handle);
        if (navigation_generation != navigation_generation_ ||
            !MatchesActiveStationTransportContext(context)) {
          return;
        }
        if (!goal_handle) {
          on_result(
              false, cancellation_requested_,
              "navigate sequence rejected station transport leg");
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
        const auto* transport = FindActiveStationTransport();
        SetState(
            transport == nullptr
                ? "ERROR"
                : robot_tasks::StationTransportPhaseName(
                      transport->state.phase),
            std::string("station transport ") +
                robot_tasks::StationTransportLegName(context.leg) +
                " navigation accepted",
            true);
      };
  options.result_callback =
      [this, context, on_result, navigation_generation, lifecycle_token](
          const GoalHandleNavigateSequence::WrappedResult& result) {
        action_lifecycle_->OnTerminal("navigate_sequence", lifecycle_token);
        if (navigation_generation != navigation_generation_ ||
            !MatchesActiveStationTransportContext(context)) {
          return;
        }
        const bool succeeded =
            result.code == rclcpp_action::ResultCode::SUCCEEDED &&
            result.result && result.result->success;
        const bool canceled =
            IsCancelledResult(result) || cancellation_requested_;
        on_result(succeeded, canceled, result.result ? result.result->message : "");
      };
  options.feedback_callback =
      [this, context, navigation_generation, lifecycle_token](
          GoalHandleNavigateSequence::SharedPtr,
          const std::shared_ptr<const NavigateSequence::Feedback> feedback) {
        if (!action_lifecycle_->IsCurrentFeedback("navigate_sequence", lifecycle_token) ||
            navigation_generation != navigation_generation_ ||
            !MatchesActiveStationTransportContext(context)) {
          return;
        }
        current_goal_index_ = feedback->current_goal_index;
        if (ManagedResumePending()) {
          return;
        }
        ObserveSequencePause(feedback->state == "paused");
        if (feedback->state == "paused") {
          SetState("PAUSED", feedback->message, true);
          return;
        }
        const auto* transport = FindActiveStationTransport();
        if (transport != nullptr && !paused_.paused()) {
          SetState(
              robot_tasks::StationTransportPhaseName(transport->state.phase),
              feedback->state + ": " + feedback->message, true);
        }
      };

  mission_active_ = true;
  autostart_sent_ = true;
  action_client_->async_send_goal(goal, options);
}

bool MissionRunnerNode::DispatchStationTransportLeg(
    const std::string& mission_id,
    const robot_tasks::StationTransportLeg leg, std::string* message) {
  const auto it = station_transport_executions_.find(mission_id);
  if (it == station_transport_executions_.end()) {
    if (message != nullptr) {
      *message = "station transport execution not found: " + mission_id;
    }
    return false;
  }

  const std::uint64_t dispatch_token = it->second.state.dispatch_token + 1U;
  const auto transition = robot_tasks::PlanStationTransportDispatch(
      it->second.state, leg, dispatch_token);
  if (!transition.accepted) {
    if (message != nullptr) {
      *message = transition.message;
    }
    return false;
  }

  it->second.state = transition.next_state;
  active_station_transport_id_ = mission_id;
  profile_ = leg == robot_tasks::StationTransportLeg::kPickup
                 ? it->second.pickup_profile
                 : it->second.dropoff_profile;
  paused_.Reset();
  cancellation_requested_ = false;
  current_goal_handle_.reset();

  const StationTransportDispatchContext context{
      mission_id, leg, dispatch_token};
  SetState(
      robot_tasks::StationTransportPhaseName(it->second.state.phase),
      transition.message, true);

  if (!action_client_->wait_for_action_server(
          std::chrono::milliseconds(server_timeout_ms_))) {
    HandleStationTransportNavigationResult(
        context, false, false,
        "navigate sequence action server unavailable");
    if (message != nullptr) {
      *message = "navigate sequence action server unavailable";
    }
    return false;
  }

  if (traffic_service_->Rolling()) {
    const std::string target = leg == robot_tasks::StationTransportLeg::kPickup
                                   ? it->second.state.pickup_station_id
                                   : it->second.state.dropoff_station_id;
    it->second.leg_path = PlanRollingLegPath(target);
    it->second.leg_index = 1;
    it->second.waiting_route = false;
    active_rolling_context_ = context;
    AdvanceRollingSegment(context);
    if (message != nullptr) {
      *message = transition.message;
    }
    return true;
  }

  NavigateSequence::Goal goal;
  goal.loop = false;
  for (const auto& waypoint : profile_->waypoints) {
    goal.goals.push_back(
        PoseStampedFromWaypoint(waypoint, profile_->frame_id, now()));
  }
  SendStationTransportGoal(goal, context);
  if (message != nullptr) {
    *message = transition.message;
  }
  return true;
}

void MissionRunnerNode::EnsureRollingStationKnown() {
  if (!rolling_station_id_.empty()) {
    return;
  }
  std::string ignored;
  const auto fleet = LoadFleet(&ignored);
  if (!fleet.has_value()) {
    return;
  }
  const auto* robot = robot_tasks::FindFleetRobot(*fleet, robot_id_);
  if (robot != nullptr) {
    rolling_station_id_ = robot->current_station_id;
  }
}

std::optional<std::vector<std::string>> MissionRunnerNode::FindRouteAvoidingBlocks(
    const robot_tasks::StationCatalog& catalog, const std::string& from,
    const std::string& to) const {
  auto filtered = catalog;
  for (auto& edge : filtered.edges) {
    const auto lock = context_.route_locks.find(robot_tasks::RouteLockId(edge.from, edge.to));
    if (lock != context_.route_locks.end() && robot_tasks::IsTrafficBlockOwner(lock->second)) {
      edge.enabled = false;
    }
  }
  return robot_tasks::FindRoutePath(filtered, from, to);
}

std::vector<std::string> MissionRunnerNode::PlanRollingLegPath(const std::string& target) {
  EnsureRollingStationKnown();
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (catalog.has_value() && !rolling_station_id_.empty() &&
      robot_tasks::FindStation(*catalog, rolling_station_id_) != nullptr) {
    if (rolling_station_id_ == target) {
      return {target};
    }
    auto route = FindRouteAvoidingBlocks(*catalog, rolling_station_id_, target);
    if (!route.has_value()) {
      route = robot_tasks::FindRoutePath(*catalog, rolling_station_id_, target);
    }
    if (route.has_value() && route->size() >= 2U) {
      return *route;
    }
  }
  // 位置未知或不在路网上：直接开往目标，只申请目标路口。
  return {"", target};
}

void MissionRunnerNode::AdvanceRollingSegment(const StationTransportDispatchContext& context) {
  if (!MatchesActiveStationTransportContext(context)) {
    return;
  }
  auto& record = station_transport_executions_.at(context.mission_id);
  if (record.leg_index >= record.leg_path.size()) {
    record.waiting_route = false;
    HandleStationTransportNavigationResult(
        context, true, false, "station navigation completed");
    return;
  }
  if (paused_.paused()) {
    record.waiting_route = true;
    return;
  }
  const std::string from = record.leg_path[record.leg_index - 1];
  const std::string next = record.leg_path[record.leg_index];
  const auto decision =
      traffic_service_->RequestRouteSegment(
          robot_id_, from, next, record.priority, {}, record.leg_path.back());
  if (decision.granted) {
    if (record.waiting_route) {
      RecordMissionEventFor(
          context.mission_id, "ROUTE_GRANTED", current_state_, decision.message, true);
    }
    record.waiting_route = false;
    SendRollingSegmentGoal(context, next);
    return;
  }
  if (decision.queued) {
    if (!record.waiting_route) {
      record.waiting_route = true;
      SetState("WAIT_ROUTE", "waiting for route " + from + " -> " + next + ": " +
                                 decision.message, true);
    }
    return;
  }
  if (decision.replan_required) {
    const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
    const std::string target = record.leg_path.back();
    if (catalog.has_value() && !from.empty()) {
      const auto route = FindRouteAvoidingBlocks(*catalog, from, target);
      if (route.has_value() && route->size() >= 2U &&
          std::vector<std::string>(record.leg_path.begin() + record.leg_index - 1,
                                   record.leg_path.end()) != *route) {
        record.leg_path = *route;
        record.leg_index = 1;
        RecordMissionEventFor(
            context.mission_id, "ROUTE_REPLANNED", current_state_,
            "route blocked, replanned " + from + " -> " + target, true);
        AdvanceRollingSegment(context);
        return;
      }
    }
    if (!record.waiting_route) {
      record.waiting_route = true;
      SetState("WAIT_ROUTE", "route blocked, waiting for unblock: " + decision.message, true);
    }
    return;
  }
  record.waiting_route = false;
  HandleStationTransportNavigationResult(
      context, false, false, "route segment request failed: " + decision.message);
}

void MissionRunnerNode::SendRollingSegmentGoal(
    const StationTransportDispatchContext& context, const std::string& next) {
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  const auto* station =
      catalog.has_value() ? robot_tasks::FindStation(*catalog, next) : nullptr;
  if (station == nullptr) {
    HandleStationTransportNavigationResult(
        context, false, false, "unknown station in rolling route: " + next);
    return;
  }
  NavigateSequence::Goal goal;
  goal.loop = false;
  goal.goals.push_back(PoseStampedFromWaypoint(
      robot_tasks::MissionWaypoint{station->x, station->y, station->yaw},
      station->frame_id.empty() ? "map" : station->frame_id, now()));
  SendStationTransportGoal(
      goal, context,
      [this, context, next](
          const bool succeeded, const bool canceled, const std::string& message) {
        OnRollingSegmentResult(context, next, succeeded, canceled, message);
      });
}

void MissionRunnerNode::OnRollingSegmentResult(
    const StationTransportDispatchContext& context, const std::string& next,
    const bool succeeded, const bool canceled, const std::string& message) {
  if (!MatchesActiveStationTransportContext(context)) {
    return;
  }
  if (!succeeded) {
    HandleStationTransportNavigationResult(context, false, canceled, message);
    return;
  }
  auto& record = station_transport_executions_.at(context.mission_id);
  const std::string previous = record.leg_path[record.leg_index - 1];
  rolling_station_id_ = next;
  mission_active_ = false;
  current_goal_handle_.reset();
  // 到达后释放身后的边和上一个路口，继续占着当前路口。
  std::vector<std::string> behind;
  if (!previous.empty() && previous != next) {
    behind.push_back(robot_tasks::RouteLockId(previous, next));
    behind.push_back(robot_tasks::RouteNodeLockId(previous));
  }
  if (!behind.empty()) {
    traffic_service_->ReleaseRouteSegment(robot_id_, behind);
  }
  ++record.leg_index;
  AdvanceRollingSegment(context);
}

void MissionRunnerNode::OnTrafficGrant(const std::string& event, const robot_tasks::RouteGrant& grant) {
  if (grant.robot_id != robot_id_) {
    return;
  }
  auto* transport = FindActiveStationTransport();
  if (transport == nullptr || !transport->waiting_route ||
      !MatchesActiveStationTransportContext(active_rolling_context_)) {
    if (event == "granted") {
      // 没人在等这份授予（任务已结束）：还回去，只留当前路口。
      ReleaseRobotRouteExceptCurrent();
    }
    return;
  }
  // 授予发生在别的车释放的调用栈里，放到下一轮执行器再处理，避免重入。
  const auto context = active_rolling_context_;
  auto timer = std::make_shared<rclcpp::TimerBase::SharedPtr>();
  *timer = create_wall_timer(std::chrono::milliseconds(1), [this, context, timer]() {
    (*timer)->cancel();
    AdvanceRollingSegment(context);
    timer->reset();
  });
}

void MissionRunnerNode::RetryRollingRoute() {
  if (!traffic_service_->Rolling() || mission_active_) {
    return;
  }
  const auto* transport = FindActiveStationTransport();
  if (transport == nullptr || !transport->waiting_route) {
    return;
  }
  AdvanceRollingSegment(active_rolling_context_);
}

void MissionRunnerNode::ReleaseRobotRouteExceptCurrent() {
  auto owned = robot_tasks::RouteResourcesOwnedBy(robot_id_, context_.route_locks);
  const auto current_node = robot_tasks::RouteNodeLockId(rolling_station_id_);
  owned.erase(
      std::remove(owned.begin(), owned.end(), current_node), owned.end());
  if (!owned.empty()) {
    traffic_service_->ReleaseRouteSegment(robot_id_, owned);
  }
}
