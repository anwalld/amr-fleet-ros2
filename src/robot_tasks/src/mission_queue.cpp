#include "robot_tasks/mission_queue.hpp"

#include <algorithm>

namespace robot_tasks {
namespace {

int QueueSizeAsInt(const std::size_t queue_size) {
  return static_cast<int>(queue_size);
}

bool IsNonEmptyDigits(const std::string& text) {
  if (text.empty()) {
    return false;
  }
  return std::all_of(text.begin(), text.end(), [](const unsigned char ch) {
    return ch >= '0' && ch <= '9';
  });
}

bool MatchesWorkflowPrefixWithNumericStep(
    const std::string& mission_id, const std::string& prefix) {
  if (mission_id.rfind(prefix, 0) != 0) {
    return false;
  }
  return IsNonEmptyDigits(mission_id.substr(prefix.size()));
}

bool ExtractUniqueLegacyWorkflowOrderId(
    const std::string& mission_id, std::string* order_id, bool* ambiguous) {
  static constexpr const char* kPrefixes[] = {
      "station_order_fleet_",
      "facility_action_",
      "station_sequence_",
  };
  for (const char* raw_prefix : kPrefixes) {
    const std::string prefix(raw_prefix);
    if (mission_id.rfind(prefix, 0) != 0) {
      continue;
    }
    const std::string rest = mission_id.substr(prefix.size());
    const std::string marker = "_step_";
    const auto last_pos = rest.rfind(marker);
    if (last_pos == std::string::npos) {
      return false;
    }
    const std::string candidate_order = rest.substr(0, last_pos);
    const std::string step_suffix = rest.substr(last_pos + marker.size());
    if (!candidate_order.empty() && IsNonEmptyDigits(step_suffix)) {
      *order_id = candidate_order;
      *ambiguous = false;
      return true;
    }
    *ambiguous = true;
    return true;
  }
  return false;
}

bool ExtractUniqueLegacyBatchOwnership(
    const std::string& mission_id, std::string* batch_id, std::string* order_id, bool* ambiguous) {
  static const std::string kPrefix = "station_order_batch_";
  if (mission_id.rfind(kPrefix, 0) != 0) {
    return false;
  }
  const std::string rest = mission_id.substr(kPrefix.size());
  const std::string marker = "_order_";
  const auto first_pos = rest.find(marker);
  if (first_pos == std::string::npos) {
    *ambiguous = true;
    return true;
  }
  const auto second_pos = rest.find(marker, first_pos + marker.size());
  const std::string candidate_batch = rest.substr(0, first_pos);
  const std::string candidate_order = rest.substr(first_pos + marker.size());
  if (second_pos != std::string::npos || candidate_batch.empty() || candidate_order.empty()) {
    *ambiguous = true;
    return true;
  }
  *batch_id = candidate_batch;
  *order_id = candidate_order;
  *ambiguous = false;
  return true;
}

}  // namespace

void SortMissionQueue(std::vector<QueuedMission>& queue) {
  std::stable_sort(queue.begin(), queue.end(), [](const QueuedMission& lhs, const QueuedMission& rhs) {
    if (lhs.priority != rhs.priority) {
      return lhs.priority > rhs.priority;
    }
    return lhs.sequence < rhs.sequence;
  });
}

bool MissionIdQueued(const std::vector<QueuedMission>& queue, const std::string& mission_id) {
  return std::any_of(queue.begin(), queue.end(), [&](const QueuedMission& mission) {
    return mission.profile.mission_id == mission_id;
  });
}

std::size_t RemoveQueuedMissionById(
    std::vector<QueuedMission>& queue, const std::string& mission_id) {
  const auto before = queue.size();
  queue.erase(
      std::remove_if(
          queue.begin(), queue.end(),
          [&](const QueuedMission& mission) { return mission.profile.mission_id == mission_id; }),
      queue.end());
  return before - queue.size();
}

bool ReprioritizeQueuedMission(
    std::vector<QueuedMission>& queue, const std::string& mission_id, const int priority) {
  for (auto& mission : queue) {
    if (mission.profile.mission_id == mission_id) {
      mission.priority = priority;
      return true;
    }
  }
  return false;
}

QueuedMissionStartDecision DecideQueuedMissionStart(
    const QueuedMissionStartRequest& request) {
  QueuedMissionStartDecision decision;
  if (request.preempt_current && request.mission_active) {
    decision.run_queue = true;
    decision.request_queue_start = true;
    decision.cancel_active = true;
    return decision;
  }
  if (request.start_if_idle && !request.mission_active) {
    decision.run_queue = true;
    decision.request_queue_start = true;
  }
  return decision;
}

bool MissionBelongsToWorkflowOrder(
    const std::string& mission_id, const std::string& order_id) {
  if (order_id.empty()) {
    return false;
  }
  const auto fleet_prefix = "station_order_fleet_" + order_id + "_step_";
  const auto facility_prefix = "facility_action_" + order_id + "_step_";
  const auto station_sequence_prefix = "station_sequence_" + order_id + "_step_";
  return MatchesWorkflowPrefixWithNumericStep(mission_id, fleet_prefix) ||
         MatchesWorkflowPrefixWithNumericStep(mission_id, facility_prefix) ||
         MatchesWorkflowPrefixWithNumericStep(mission_id, station_sequence_prefix);
}

bool MissionBelongsToWorkflowOrder(
    const MissionProfile& profile, const std::string& order_id) {
  if (order_id.empty() || profile.ownership_ambiguous) {
    return false;
  }
  if (!profile.workflow_order_id.empty()) {
    return profile.workflow_order_id == order_id;
  }
  return MissionBelongsToWorkflowOrder(profile.mission_id, order_id);
}

bool MissionBelongsToStationOrderBatch(
    const std::string& mission_id, const std::string& batch_id) {
  if (batch_id.empty()) {
    return false;
  }
  const auto batch_prefix = "station_order_batch_" + batch_id + "_order_";
  if (mission_id.rfind(batch_prefix, 0) != 0) {
    return false;
  }
  const auto order_suffix = mission_id.substr(batch_prefix.size());
  if (order_suffix.empty() || order_suffix.find("_order_") != std::string::npos) {
    return false;
  }
  return true;
}

bool MissionBelongsToStationOrderBatch(
    const MissionProfile& profile, const std::string& batch_id) {
  if (batch_id.empty() || profile.ownership_ambiguous) {
    return false;
  }
  if (!profile.batch_id.empty()) {
    return profile.batch_id == batch_id;
  }
  return MissionBelongsToStationOrderBatch(profile.mission_id, batch_id);
}

void ResolveLegacyMissionOwnership(MissionProfile* profile) {
  if (profile == nullptr || profile->ownership_ambiguous ||
      !profile->workflow_order_id.empty() || !profile->batch_id.empty()) {
    return;
  }
  std::string batch_id;
  std::string order_id;
  bool ambiguous = false;
  if (ExtractUniqueLegacyBatchOwnership(profile->mission_id, &batch_id, &order_id, &ambiguous)) {
    if (ambiguous) {
      profile->ownership_ambiguous = true;
      profile->batch_id.clear();
      profile->order_id.clear();
    } else {
      profile->batch_id = std::move(batch_id);
      profile->order_id = std::move(order_id);
    }
    return;
  }
  std::string workflow_order_id;
  if (ExtractUniqueLegacyWorkflowOrderId(profile->mission_id, &workflow_order_id, &ambiguous)) {
    if (ambiguous) {
      profile->ownership_ambiguous = true;
      profile->workflow_order_id.clear();
    } else {
      profile->workflow_order_id = std::move(workflow_order_id);
    }
  }
}

std::optional<std::string> PausedWorkflowForMission(
    const std::string& mission_id, const std::unordered_set<std::string>& paused_order_ids) {
  for (const auto& order_id : paused_order_ids) {
    if (MissionBelongsToWorkflowOrder(mission_id, order_id)) {
      return order_id;
    }
  }
  return std::nullopt;
}

std::optional<std::string> PausedWorkflowForMission(
    const MissionProfile& profile, const std::unordered_set<std::string>& paused_order_ids) {
  if (profile.ownership_ambiguous) {
    return std::nullopt;
  }
  if (!profile.workflow_order_id.empty()) {
    if (paused_order_ids.find(profile.workflow_order_id) != paused_order_ids.end()) {
      return profile.workflow_order_id;
    }
    return std::nullopt;
  }
  return PausedWorkflowForMission(profile.mission_id, paused_order_ids);
}

std::vector<std::string> QueuedWorkflowMissionIds(
    const std::vector<QueuedMission>& queue, const std::string& order_id) {
  std::vector<std::string> mission_ids;
  for (const auto& mission : queue) {
    if (MissionBelongsToWorkflowOrder(mission.profile, order_id)) {
      mission_ids.push_back(mission.profile.mission_id);
    }
  }
  return mission_ids;
}

std::size_t RemoveQueuedWorkflowMissions(
    std::vector<QueuedMission>& queue, const std::string& order_id,
    std::vector<std::string>* removed_mission_ids) {
  const auto before = queue.size();
  const auto removed_end = std::remove_if(
      queue.begin(), queue.end(), [&](const QueuedMission& mission) {
        if (!MissionBelongsToWorkflowOrder(mission.profile, order_id)) {
          return false;
        }
        if (removed_mission_ids != nullptr) {
          removed_mission_ids->push_back(mission.profile.mission_id);
        }
        return true;
      });
  queue.erase(removed_end, queue.end());
  return before - queue.size();
}

std::size_t RemoveQueuedStationOrderBatchMissions(
    std::vector<QueuedMission>& queue, const std::string& batch_id,
    std::vector<std::string>* removed_mission_ids) {
  const auto before = queue.size();
  const auto removed_end = std::remove_if(
      queue.begin(), queue.end(), [&](const QueuedMission& mission) {
        if (!MissionBelongsToStationOrderBatch(mission.profile, batch_id)) {
          return false;
        }
        if (removed_mission_ids != nullptr) {
          removed_mission_ids->push_back(mission.profile.mission_id);
        }
        return true;
      });
  queue.erase(removed_end, queue.end());
  return before - queue.size();
}

std::vector<std::string> ReprioritizeQueuedMissionBatch(
    std::vector<QueuedMission>& queue, const std::vector<std::string>& mission_ids,
    const std::vector<int>& priorities) {
  std::vector<std::string> updated_mission_ids;
  const auto count = std::min(mission_ids.size(), priorities.size());
  for (std::size_t index = 0; index < count; ++index) {
    for (auto& mission : queue) {
      if (mission.profile.mission_id == mission_ids[index]) {
        mission.priority = priorities[index];
        updated_mission_ids.push_back(mission_ids[index]);
        break;
      }
    }
  }
  return updated_mission_ids;
}

std::optional<std::size_t> FindNextRunnableMissionIndex(
    const std::vector<QueuedMission>& queue,
    const std::unordered_set<std::string>& paused_order_ids) {
  for (std::size_t index = 0; index < queue.size(); ++index) {
    if (queue[index].profile.ownership_ambiguous) {
      continue;
    }
    if (!PausedWorkflowForMission(queue[index].profile, paused_order_ids).has_value()) {
      return index;
    }
  }
  return std::nullopt;
}

MissionQueueDispatchResult PopNextRunnableMission(
    std::vector<QueuedMission> queue,
    const std::unordered_set<std::string>& paused_order_ids) {
  MissionQueueDispatchResult result;
  result.remaining_queue = queue;
  if (queue.empty()) {
    result.queue_empty = true;
    result.message = "mission queue is empty";
    return result;
  }

  const auto next_index = FindNextRunnableMissionIndex(queue, paused_order_ids);
  if (!next_index.has_value()) {
    result.all_paused = true;
    result.message = "all queued workflow missions are paused";
    return result;
  }

  auto next_it = result.remaining_queue.begin() + static_cast<std::ptrdiff_t>(*next_index);
  result.mission = *next_it;
  result.remaining_queue.erase(next_it);
  result.success = true;
  result.message = "queued mission selected";
  return result;
}

MissionQueueAdmissionDecision PlanMissionQueueAdmission(
    const MissionQueueAdmissionRequest& request) {
  MissionQueueAdmissionDecision decision;
  decision.queue_size = QueueSizeAsInt(request.queue_size);
  decision.message = request.message;
  decision.set_state = request.set_state_when_idle && !request.mission_active;
  decision.state_message = request.message;
  return decision;
}

MissionSubmitGateDecision PlanMissionSubmitGate(
    const MissionSubmitGateRequest& request) {
  MissionSubmitGateDecision decision;
  decision.mission_id = request.mission_id;

  if (request.mission_already_active_or_queued) {
    decision.reject_reason = "duplicate";
    decision.message = request.duplicate_message_prefix +
                       " already active or queued: " + request.mission_id;
    return decision;
  }

  if (!request.preflight.allowed) {
    decision.reject_reason = "preflight";
    decision.message = request.preflight_message_prefix +
                       " preflight rejected: " + request.preflight.message;
    return decision;
  }

  decision.accepted = true;
  decision.reject_reason = "none";
  return decision;
}

QueuedMissionCancelDecision PlanQueuedMissionCancel(
    const QueuedMissionCancelRequest& request) {
  QueuedMissionCancelDecision decision;
  decision.remaining_queue = request.queue;

  const auto removed = RemoveQueuedMissionById(decision.remaining_queue, request.mission_id);
  if (removed > 0U) {
    decision.success = true;
    decision.release_mission_ids.push_back(request.mission_id);
    decision.message = "removed queued mission " + request.mission_id;
    decision.set_state = !request.mission_active;
    decision.state_message = decision.message;
    decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
    return decision;
  }

  if (request.cancel_active && request.mission_active &&
      request.active_mission_id == request.mission_id) {
    decision.success = true;
    decision.active_cancel_requested = true;
    decision.message = "active mission cancel requested: " + request.mission_id;
    decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
    return decision;
  }

  decision.message = "mission not queued" +
                     std::string(request.cancel_active ? " or active: " : ": ") +
                     request.mission_id;
  decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
  return decision;
}

StationOrderBatchCancelDecision PlanStationOrderBatchCancel(
    const StationOrderBatchCancelRequest& request) {
  StationOrderBatchCancelDecision decision;
  decision.remaining_queue = request.queue;

  RemoveQueuedStationOrderBatchMissions(
      decision.remaining_queue, request.batch_id, &decision.canceled_mission_ids);
  decision.release_mission_ids = decision.canceled_mission_ids;

  MissionProfile active_profile;
  active_profile.mission_id = request.active_mission_id;
  active_profile.batch_id = request.active_batch_id;
  active_profile.ownership_ambiguous = request.active_ownership_ambiguous;
  if (request.cancel_active && request.mission_active &&
      MissionBelongsToStationOrderBatch(active_profile, request.batch_id)) {
    decision.active_cancel_requested = true;
    decision.canceled_mission_ids.push_back(request.active_mission_id);
  }

  decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
  decision.success = !decision.canceled_mission_ids.empty() ||
                     decision.active_cancel_requested;
  decision.message =
      decision.success
          ? "canceled station order batch " + request.batch_id + " mission_count=" +
                std::to_string(decision.canceled_mission_ids.size())
          : "station order batch has no queued" +
                std::string(request.cancel_active ? " or active" : "") +
                " mission: " + request.batch_id;
  decision.set_state = decision.success && !request.mission_active;
  decision.state_message = decision.message;
  return decision;
}

StationOrderBatchSubmitPlan PlanStationOrderBatchSubmit(
    const StationOrderBatchSubmitRequest& request) {
  StationOrderBatchSubmitPlan plan;
  if (request.batch_id.empty()) {
    plan.message = "batch_id is empty";
    return plan;
  }

  const auto order_count = request.original_order_ids.size();
  if (order_count == 0U || request.sanitized_order_ids.size() != order_count ||
      request.pickup_station_ids.size() != order_count ||
      request.dropoff_station_ids.size() != order_count) {
    plan.message = "batch order_ids, pickup_station_ids and dropoff_station_ids size mismatch";
    return plan;
  }

  plan.accepted = true;
  for (std::size_t index = 0; index < order_count; ++index) {
    StationOrderBatchItemPlan item;
    item.original_order_id = request.original_order_ids[index];
    item.order_id = request.sanitized_order_ids[index];
    if (item.order_id.empty()) {
      item.reject_order_id = item.original_order_id;
      item.reject_message = "order_id is empty";
      plan.items.push_back(item);
      if (!request.continue_on_error) {
        break;
      }
      continue;
    }

    item.accepted = true;
    item.station_order_id =
        "batch_" + request.batch_id + "_order_" + item.order_id;
    item.pickup_station = request.pickup_station_ids[index];
    item.dropoff_station = request.dropoff_station_ids[index];
    item.priority = request.priority - static_cast<int>(index);
    item.start_if_idle = request.start_if_idle && index == 0U;
    item.preempt_current = request.preempt_current && index == 0U;
    plan.items.push_back(item);
  }
  return plan;
}

StationOrderBatchSubmitSummary PlanStationOrderBatchSubmitSummary(
    const std::string& batch_id, const bool continue_on_error, const int accepted_count,
    const int rejected_count) {
  StationOrderBatchSubmitSummary summary;
  summary.accepted_count = accepted_count;
  summary.rejected_count = rejected_count;
  summary.success = accepted_count > 0 && rejected_count == 0;
  if (continue_on_error && accepted_count > 0) {
    summary.success = true;
  }
  summary.message = "station order batch " + batch_id + " accepted=" +
                    std::to_string(accepted_count) + " rejected=" +
                    std::to_string(rejected_count);
  return summary;
}

QueuedMissionReprioritizeDecision PlanQueuedMissionReprioritize(
    const QueuedMissionReprioritizeRequest& request) {
  QueuedMissionReprioritizeDecision decision;
  decision.remaining_queue = request.queue;
  if (ReprioritizeQueuedMission(decision.remaining_queue, request.mission_id, request.priority)) {
    SortMissionQueue(decision.remaining_queue);
    decision.success = true;
    decision.updated_mission_ids.push_back(request.mission_id);
    decision.message = "reprioritized queued mission " + request.mission_id + " to " +
                       std::to_string(request.priority);
    decision.set_state = !request.mission_active;
    decision.state_message = decision.message;
    decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
    return decision;
  }

  decision.message = "mission not queued: " + request.mission_id;
  decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
  return decision;
}

QueuedMissionReprioritizeDecision PlanQueuedMissionBatchReprioritize(
    const QueuedMissionBatchReprioritizeRequest& request) {
  QueuedMissionReprioritizeDecision decision;
  decision.remaining_queue = request.queue;
  if (request.mission_ids.size() != request.priorities.size()) {
    decision.message = "mission_ids and priorities size mismatch";
    decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
    return decision;
  }

  decision.updated_mission_ids = ReprioritizeQueuedMissionBatch(
      decision.remaining_queue, request.mission_ids, request.priorities);
  SortMissionQueue(decision.remaining_queue);
  decision.success = decision.updated_mission_ids.size() == request.mission_ids.size();
  decision.message = "reprioritized " +
                     std::to_string(decision.updated_mission_ids.size()) +
                     " queued mission(s)";
  decision.set_state = !request.mission_active && !decision.updated_mission_ids.empty();
  decision.state_message = decision.message;
  decision.queue_size = QueueSizeAsInt(decision.remaining_queue.size());
  return decision;
}

}  // namespace robot_tasks
