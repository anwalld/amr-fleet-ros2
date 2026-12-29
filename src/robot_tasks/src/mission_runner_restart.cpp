#include "mission_runner_node.hpp"

using namespace std::chrono_literals;
using robot_tasks::SanitizeId;

void MissionRunnerNode::PauseMission(
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (!RunnerBusy()) {
    response->success = false;
    response->message = "no active mission profile to pause";
    return;
  }
  const auto previous_pause = paused_;
  paused_.Set(robot_tasks::PauseSource::kOperator, true);
  if (!(mission_active_ ? UpdateSequencePause(true, true) : PersistRestartState())) {
    paused_ = previous_pause;
    response->success = false;
    response->message = "cannot persist mission restart state";
    return;
  }
  SetState("PAUSED", "mission profile pause requested", true);
  response->success = true;
  response->message = "mission profile pause requested";
}

void MissionRunnerNode::ResumeMission(
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (!RunnerBusy() || !paused_.paused()) {
    response->success = false;
    response->message = "no paused mission profile to resume";
    return;
  }
  using robot_tasks::PauseSource;
  if (paused_.Has(PauseSource::kLocalization) || paused_.Has(PauseSource::kObstacle) ||
      (localization_pause_on_lost_ &&
       (localization_state_ == "LOST" || localization_state_ == "RELOCALIZING")) ||
      (safety_obstacle_pause_on_blockage_ && safety_obstacle_blocked_)) {
    response->success = false;
    response->message = "mission remains paused while a hazard is active";
    return;
  }
  if (paused_.Has(PauseSource::kWorkflow)) {
    response->success = false;
    response->message = "mission remains paused by its workflow";
    return;
  }
  const auto previous_pause = paused_;
  paused_.Set(PauseSource::kOperator, false);
  paused_.Set(PauseSource::kNavigation, false);
  if (!(mission_active_ ? UpdateSequencePause(false, true) : PersistRestartState())) {
    paused_ = previous_pause;
    response->success = false;
    response->message = "cannot persist mission restart state";
    return;
  }
  SetState(ResumeDisplayState(), "mission profile resume requested", true);
  response->success = true;
  response->message = "mission profile resume requested";
}

void MissionRunnerNode::CancelMission(
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  if (!RunnerBusy()) {
    response->success = false;
    response->message = "no active mission profile to cancel";
    return;
  }
  const auto result = RequestActiveMissionCancel("mission profile cancellation requested");
  response->success = static_cast<bool>(result);
  response->message = result.message;
}

void MissionRunnerNode::GetMissionRecoveryState(const std::shared_ptr<robot_interfaces_mission::srv::GetMissionRecoveryState::Response>& response) const {
  response->success = true;
  response->message = "mission recovery state";
  response->enabled = failure_recovery_enabled_;
  response->policy = failure_recovery_policy_;
  response->retry_limit = std::max(0, failure_retry_limit_);
  response->retry_count = current_failure_retry_count_;
  response->last_failed_mission_id = last_failed_mission_id_;
  response->last_failure_message = last_failure_message_;
  response->last_recovery_action = last_recovery_action_;
}

void MissionRunnerNode::ListMissionEvents(
    const std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::ListMissionEvents::Response>& response) const {
  const auto limit = robot_tasks::NormalizeEventLimit(request->limit, 20U, 200U);
  const auto events = robot_tasks::SelectRecentMissionEvents(
      mission_events_, limit, request->state_filter, request->mission_id_filter);
  for (const auto& event : events) {
    response->stamp.push_back(event.stamp);
    response->mission_ids.push_back(event.mission_id);
    response->states.push_back(event.state);
    response->previous_states.push_back(event.previous_state);
    response->messages.push_back(event.message);
    response->recoverable.push_back(event.recoverable);
  }
  response->success = true;
  response->message = "loaded " + std::to_string(events.size()) + " mission event(s)";
}

void MissionRunnerNode::ResetMissionRecoveryState(
    const std::shared_ptr<std_srvs::srv::Trigger::Response>& response) {
  const auto* transport = FindActiveStationTransport();
  if (transport != nullptr &&
      transport->state.phase ==
          robot_tasks::StationTransportPhase::kNeedsOperator) {
    response->success = false;
    response->message =
        "clear the physical payload with /v2/set_payload_loaded before resetting recovery";
    return;
  }
  current_failure_retry_count_ = 0;
  active_recovery_mission_id_.clear();
  last_failed_mission_id_.clear();
  last_failure_message_.clear();
  last_recovery_action_.clear();
  if (current_state_ == "NEEDS_OPERATOR") {
    SetState("READY", "mission recovery state reset", true);
  }
  response->success = true;
  response->message = "mission recovery state reset";
}

void MissionRunnerNode::HandleMissionFailure(const std::string& failure_message, const bool completed_dock) {
  const std::string mission_id = profile_.has_value() ? profile_->mission_id : "";
  last_failed_mission_id_ = mission_id;
  last_failure_message_ = failure_message;

  robot_tasks::MissionRecoveryConfig config;
  config.enabled = failure_recovery_enabled_ &&
      next_queue_sequence_ != std::numeric_limits<std::uint64_t>::max();
  config.policy = failure_recovery_policy_;
  config.retry_limit = std::max(0, failure_retry_limit_);

  robot_tasks::MissionRecoveryBehaviorTreeInput input;
  input.config = config;
  input.retry_count = current_failure_retry_count_;
  input.is_dock_mission = completed_dock;
  input.mission_id = mission_id;
  input.failure_message = failure_message;
  input.mission_file = mission_file_;
  input.recovery_priority = failure_recovery_priority_;
  input.next_queue_sequence = next_queue_sequence_;
  if (profile_.has_value()) {
    input.active_profile = *profile_;
  }

  const auto recovery = robot_tasks::TickMissionRecoveryBehaviorTree(input);
  current_failure_retry_count_ = recovery.retry_count;
  next_queue_sequence_ = recovery.next_queue_sequence;
  last_recovery_action_ = recovery.decision.action;

  if (recovery.retry_mission.has_value()) {
    mission_queue_.push_back(*recovery.retry_mission);
    SortMissionQueue();
    queue_running_ = recovery.queue_running;
    queue_start_requested_ = recovery.queue_start_requested;
    SetState(recovery.state, recovery.state_message, recovery.recoverable);
    return;
  }
  if (recovery.request_dock_return) {
    SetState(recovery.state, recovery.state_message, recovery.recoverable);
    RequestDockReturn("mission failure recovery for " + mission_id, nullptr);
    return;
  }
  if (recovery.stop_queue) {
    queue_running_ = false;
    queue_start_requested_ = false;
    SetState(recovery.state, recovery.state_message, recovery.recoverable);
    return;
  }
  SetState(recovery.state, recovery.state_message, recovery.recoverable);
}

MissionRunnerNode::CancelResult MissionRunnerNode::CommitMissionCancellation(
    std::vector<QueuedMission> queue, const bool cancel_active, const std::string& message,
    const std::vector<std::string>& releases) {
  const auto active = cancel_active ? ActiveMissionId() : "";
  const auto release = [&] {
    for (const auto& id : releases) {
      if (id == active) {
        continue;
      }
      ReleaseAllResourcesForMission(id);
      station_transport_executions_.erase(id);
    }
  };
  if (cancel_active) {
    return RequestActiveMissionCancel(message, std::move(queue), std::nullopt, release);
  }
  if (!CommitMissionQueue(std::move(queue))) {
    return {CancelOutcome::kPersistenceFailed, "cannot persist mission restart state"};
  }
  release();
  return {CancelOutcome::kCommitted, message};
}

MissionRunnerNode::CancelResult MissionRunnerNode::RequestActiveMissionCancel(
    const std::string& message, std::optional<std::vector<QueuedMission>> queue,
    const std::optional<std::uint64_t> admission_sequence, const std::function<void()>& after_commit) {
  auto fields = std::tie(next_queue_sequence_, queue_running_, queue_start_requested_, paused_,
                         cancellation_requested_, active_station_transport_id_, current_goal_handle_,
                         mission_active_);
  const auto before = std::apply([](const auto&... values) { return std::tuple(values...); }, fields);
  auto* transport = mission_active_ ? nullptr : FindActiveStationTransport();
  const auto previous_transport = transport ? std::optional(transport->state) : std::nullopt;
  const bool was_held = dispatch_held_;
  const bool new_hold = paused_.Has(robot_tasks::PauseSource::kOperator) && !was_held;
  if (new_hold) {
    dispatch_held_ = true;
    ++dispatch_hold_generation_;
  }
  using robot_tasks::StationTransportTransition;
  const auto transition = transport ? std::optional(PlanStationTransportCancel(transport->state))
                                    : std::optional<StationTransportTransition>{};
  const bool terminal = transition && transition->release_resources;
  std::string rejection;
  if (transition && !transition->accepted) {
    rejection = transition->message;
  } else if (terminal && (!profile_ || profile_->mission_id != transport->state.mission_id)) {
    rejection = "active station transport profile does not match";
  }
  if (rejection.empty()) {
    if (queue) {
      mission_queue_.swap(*queue);
    }
    if (admission_sequence) {
      next_queue_sequence_ = *admission_sequence;
      queue_running_ = queue_start_requested_ = true;
    }
    if (transport) {
      transport->state = transition->next_state;
      if (terminal) {
        active_station_transport_id_.clear();
        current_goal_handle_.reset();
        mission_active_ = false;
      }
    }
    if (!transport || terminal) {
      cancellation_requested_ = !terminal;
      paused_.Reset();
    }
  }
  if (!PersistRestartState()) {
    if (queue && rejection.empty()) {
      mission_queue_.swap(*queue);
    }
    fields = before;
    if (transport) {
      transport->state = *previous_transport;
    }
    return {CancelOutcome::kPersistenceFailed, "cannot persist mission restart state"};
  }
  if (!rejection.empty()) {
    SetState("ERROR", rejection, false);
    return {CancelOutcome::kRejected, rejection};
  }
  if (after_commit) {
    after_commit();
  }
  if (transport) {
    const auto& mission_id = previous_transport->mission_id;
    if (terminal) {
      ReleaseAllResourcesForMission(mission_id);
      FinishStationTransportTerminal(mission_id, "CANCELED", transition->message, false);
    } else {
      SetState("NEEDS_OPERATOR", transition->message, false);
    }
    return {CancelOutcome::kCommitted, transition->message};
  }
  SetState("CANCELING", message, true);
  // 4.3：末代撤销登记（含句柄尚未返回的迟到取消补偿）。
  action_lifecycle_->HaltSlot("navigate_sequence");
  if (use_legacy_cancel_service_) {
    SendControlRequest(cancel_client_, cancel_service_name_);
  }
  return {CancelOutcome::kCommitted, message};
}

bool MissionRunnerNode::ManagedResumePending() const {
  return !use_legacy_pause_services_ && mission_active_ && current_goal_handle_ &&
      managed_pause_generation_ == navigation_generation_ && !managed_pause_requested_ &&
      managed_pause_revision_ != managed_pause_ack_;
}

const char* MissionRunnerNode::ResumeDisplayState() const {
  return ManagedResumePending() ? "RESUMING" : "RUNNING";
}

void MissionRunnerNode::ObserveSequencePause(const bool feedback_paused) {
  if (use_legacy_pause_services_ || !feedback_paused ||
      managed_pause_generation_ != navigation_generation_ ||
      !managed_pause_revision_ || managed_pause_ack_ == managed_pause_revision_) {
    paused_.OnFeedback(feedback_paused);
  }
}

bool MissionRunnerNode::UpdateSequencePause(const bool pause, const bool require_persistence) {
  if (use_legacy_pause_services_) {
    if (require_persistence && !PersistRestartState()) {
      return false;
    }
    SendControlRequest(
        pause ? pause_client_ : resume_client_, pause ? pause_service_name_ : resume_service_name_);
    return true;
  }
  if (!current_goal_handle_ ||
      (managed_pause_generation_ == navigation_generation_ && managed_pause_revision_ &&
       managed_pause_requested_ == pause)) {
    return !require_persistence || PersistRestartState();
  }
  const auto previous_generation = managed_pause_generation_;
  const auto previous_requested = managed_pause_requested_;
  managed_pause_generation_ = navigation_generation_;
  managed_pause_requested_ = pause;
  ++managed_pause_revision_;
  const bool saved = PersistRestartState();
  if (!saved && require_persistence) {
    managed_pause_generation_ = previous_generation;
    managed_pause_requested_ = previous_requested;
    --managed_pause_revision_;
    return false;
  }
  managed_pause_next_retry_ = std::chrono::steady_clock::time_point::min();
  ReconcileSequencePause();
  return true;
}

void MissionRunnerNode::ReconcileSequencePause() {
  const auto now = std::chrono::steady_clock::now();
  if (use_legacy_pause_services_ || !current_goal_handle_ || cancellation_requested_ ||
      managed_pause_generation_ != navigation_generation_ ||
      managed_pause_revision_ == managed_pause_ack_ || now < managed_pause_next_retry_ ||
      !sequence_pause_client_->service_is_ready()) {
    return;
  }
  auto request = std::make_shared<SetSequencePause::Request>();
  request->goal_id = current_goal_handle_->get_goal_id();
  request->revision = managed_pause_revision_;
  request->paused = managed_pause_requested_;
  managed_pause_next_retry_ = now + std::chrono::milliseconds(500);
  if (managed_pause_pending_request_) {
    sequence_pause_client_->remove_pending_request(*managed_pause_pending_request_);
  }
  managed_pause_pending_request_ = sequence_pause_client_->async_send_request(
      request, [this, request, generation = navigation_generation_](
                   rclcpp::Client<SetSequencePause>::SharedFuture future) {
        if (generation != navigation_generation_ || !current_goal_handle_ ||
            request->revision != managed_pause_revision_) {
          return;
        }
        const auto response = future.get();
        if (!response->success || response->revision != request->revision) {
          return;
        }
        managed_pause_ack_ = response->revision;
        paused_.Set(robot_tasks::PauseSource::kNavigation, response->legacy_paused);
      }).request_id;
}

void MissionRunnerNode::SendControlRequest(const rclcpp::Client<std_srvs::srv::Trigger>::SharedPtr& client,
                        const std::string& service_name) {
  if (!client->service_is_ready()) {
    RCLCPP_WARN(get_logger(), "control service %s is not ready", service_name.c_str());
    return;
  }
  client->async_send_request(std::make_shared<std_srvs::srv::Trigger::Request>());
}

std::string MissionRunnerNode::ToGoalHex(const rclcpp_action::GoalUUID& goal) {
  constexpr char hex[] = "0123456789abcdef";
  std::string encoded;
  encoded.reserve(goal.size() * 2);
  for (const auto byte : goal) {
    encoded.push_back(hex[byte >> 4]);
    encoded.push_back(hex[byte & 15]);
  }
  return encoded;
}

bool MissionRunnerNode::PersistRestartState() {
  if (!restart_checkpoint_enabled_ || restart_recovery_required_) {
    return true;
  }
  robot_tasks::MissionRestartSnapshot data;
  data.robot_id = robot_id_;
  data.remote_tasks = remote_tasks_;
  data.receipts = durable_receipts_;
  data.queue = mission_queue_;
  data.paused_workflows = paused_workflow_orders_;
  data.mission_id = checkpoint_dispatch_id_.empty() ? ActiveMissionId() : checkpoint_dispatch_id_;
  if (profile_.has_value()) {
    data.active_workflow_order_id = profile_->workflow_order_id;
    data.active_batch_id = profile_->batch_id;
    data.active_order_id = profile_->order_id;
    data.active_ownership_ambiguous = profile_->ownership_ambiguous;
  }
  data.goal_uuid = current_goal_handle_ ? ToGoalHex(current_goal_handle_->get_goal_id()) : "";
  data.pause_revision = managed_pause_revision_;
  for (unsigned index = 0; index < static_cast<unsigned>(robot_tasks::PauseSource::kCount);
       ++index) {
    if (paused_.Has(static_cast<robot_tasks::PauseSource>(index))) {
      data.pause_mask |= 1U << index;
    }
  }
  data.mission_busy = RunnerBusy() || !checkpoint_dispatch_id_.empty();
  data.dispatch_held = dispatch_held_;
  if (restart_store_.Save(data)) {
    return true;
  }
  if (!dispatch_held_) {
    dispatch_held_ = true;
    ++dispatch_hold_generation_;
  }
  RCLCPP_ERROR_THROTTLE(get_logger(), *get_clock(), 3000, "cannot persist mission restart state");
  return false;
}

bool MissionRunnerNode::MatchesRemoteReply(
    const RemoteControl::Response& response, const RemoteControl::Response& requested) {
  return response.task_id == requested.task_id &&
      (requested.execution_id == 0 || response.execution_id == requested.execution_id) &&
      response.revision == requested.revision;
}

bool MissionRunnerNode::SaveConfirmedRemoteReceipt(
    const RemoteControl::Response& response, const RemoteControl::Response& requested) {
  if (!MatchesRemoteReply(response, requested)) {
    return false;
  }
  if (!response.execution_id || !response.revision ||
      (response.result != "PAUSED" && response.result != "CANCELED" &&
       response.result != "RESUMED" && response.result != "MOVE_ACCEPTED" &&
       response.result != "REJECTED")) {
    return true;
  }
  const auto key = std::make_tuple(response.task_id, response.execution_id, response.revision);
  auto previous_receipt = durable_receipts_.extract(key);
  durable_receipts_[key] = {response.success, response.message, response.latest_revision,
                            response.result};
  if (PersistRestartState()) {
    return true;
  }
  durable_receipts_.erase(key);
  if (previous_receipt) {
    durable_receipts_.insert(std::move(previous_receipt));
  }
  return false;
}

void MissionRunnerNode::ObserveRecoveredGoal(const action_msgs::msg::GoalStatusArray& current) {
  using Status = action_msgs::msg::GoalStatus;
  const auto matches = std::find_if(current.status_list.begin(), current.status_list.end(),
      [this](const auto& item) {
        return ToGoalHex(item.goal_info.goal_id.uuid) == recovered_state_->goal_uuid;
      });
  if (matches == current.status_list.end()) {
    // An unrelated current goal or an empty status array is not a terminal result.
    recovered_goal_status_ = "NOT_OBSERVED";
    recovery_live_goal_.reset();
    return;
  }
  switch (matches->status) {
    case Status::STATUS_ACCEPTED:
    case Status::STATUS_EXECUTING:
      recovery_live_goal_ = matches->goal_info.goal_id.uuid;
      recovered_goal_status_ = recovery_pause_ack_ ? "PAUSE_ACKNOWLEDGED" : "LIVE";
      return;
    case Status::STATUS_SUCCEEDED: recovered_goal_status_ = "SUCCEEDED"; break;
    case Status::STATUS_CANCELED: recovered_goal_status_ = "CANCELED"; break;
    case Status::STATUS_ABORTED: recovered_goal_status_ = "ABORTED"; break;
    default: recovered_goal_status_ = "UNCONFIRMED"; break;
  }
  recovery_live_goal_.reset();
}

void MissionRunnerNode::RecoverNavigationPause() {
  if (!recovery_live_goal_ || recovery_pause_ack_ || !sequence_pause_client_->service_is_ready() ||
      recovered_state_->pause_revision == std::numeric_limits<std::uint64_t>::max()) {
    return;
  }
  const auto time = std::chrono::steady_clock::now();
  if (time < recovery_pause_retry_) {
    return;
  }
  recovery_pause_retry_ = time + std::chrono::seconds(1);
  if (recovery_pause_pending_) {
    sequence_pause_client_->remove_pending_request(*recovery_pause_pending_);
  }
  auto request = std::make_shared<SetSequencePause::Request>();
  request->goal_id = *recovery_live_goal_;
  request->revision = recovered_state_->pause_revision + 1;
  request->paused = true;
  recovery_pause_pending_ = sequence_pause_client_->async_send_request(
      request, [this, request](rclcpp::Client<SetSequencePause>::SharedFuture future) {
        const auto reply = future.get();
        if (recovery_live_goal_ == request->goal_id && reply->success &&
            reply->revision == request->revision && reply->paused) {
          recovery_pause_ack_ = true;
          recovered_goal_status_ = "PAUSE_ACKNOWLEDGED";
        }
      }).request_id;
}

void MissionRunnerNode::ReportRestartState(std_srvs::srv::Trigger::Response& response) const {
  response.success = !restart_recovery_required_ || recovered_state_.has_value();
  if (!recovered_state_) {
    response.message = restart_recovery_required_ ? "NO_VALID_CHECKPOINT" : "LIVE";
    return;
  }
  std::ostringstream out;
  out << "checkpoint restored; dispatch held"
      << "\nmission=" << std::quoted(recovered_state_->mission_id)
      << "\ngoal=" << recovered_state_->goal_uuid
      << "\nobserved_goal_state=" << recovered_goal_status_
      << "\npause_mask=" << recovered_state_->pause_mask
      << "\nremote_assignments=" << recovered_state_->remote_tasks.size()
      << "\nremote_receipts=" << recovered_state_->receipts.size();
  for (const auto& queued : recovered_state_->queue) {
    out << "\nqueued=" << std::quoted(queued.profile.mission_id) << ' '
        << queued.priority << ' ' << queued.sequence << ' ' << queued.profile.waypoints.size();
    if (queued.profile.ownership_ambiguous) {
      out << " ownership_ambiguous=1";
    }
  }
  for (const auto& workflow : recovered_state_->paused_workflows) {
    out << "\npaused_workflow=" << std::quoted(workflow);
  }
  response.message = out.str();
}
