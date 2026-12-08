#include "robot_tasks/action_lifecycle_manager.hpp"

#include <limits>
#include <stdexcept>
#include <utility>

namespace robot_tasks {

ActionLifecycleManager::ActionLifecycleManager(CancelCallback cancel, InvalidateCallback invalidate)
    : cancel_(std::move(cancel)), invalidate_(std::move(invalidate)) {
  if (!cancel_ || !invalidate_) {
    throw std::invalid_argument("ActionLifecycleManager requires both callbacks");
  }
}

ActionLifecycleManager::Token ActionLifecycleManager::StartRequest(const Slot& slot) {
  auto& state = slots_[slot];
  const auto previous = state.latest_token;
  if (previous == std::numeric_limits<Token>::max()) {
    throw std::overflow_error("ActionLifecycleManager slot token exhausted");
  }

  const auto token = previous + 1;
  state.requests.try_emplace(token);
  state.latest_token = token;
  Revoke(slot, previous, state);
  return token;
}

void ActionLifecycleManager::HaltSlot(const Slot& slot) {
  const auto state = slots_.find(slot);
  if (state != slots_.end()) {
    Revoke(slot, state->second.latest_token, state->second);
  }
}

void ActionLifecycleManager::OnGoalResponse(const Slot& slot, Token token, GoalHandle handle) {
  const auto state = slots_.find(slot);
  if (state == slots_.end()) {
    return;
  }
  auto& requests = state->second.requests;
  const auto entry = requests.find(token);
  if (entry == requests.end() || entry->second.handle) {
    return;
  }
  if (!handle) {
    requests.erase(entry);
    return;
  }

  auto& request = entry->second;
  request.handle = std::move(handle);
  CancelIfReady(slot, token, request);
}

bool ActionLifecycleManager::OnCancelReply(const Slot& slot, Token token, CancelReply reply) {
  const auto state = slots_.find(slot);
  if (state == slots_.end()) {
    return false;
  }
  auto& requests = state->second.requests;
  const auto entry = requests.find(token);
  if (entry != requests.end() && entry->second.status.cancel_reply == CancelReply::kUnresolved) {
    entry->second.status.cancel_reply = reply;
    return true;
  }
  return false;
}

void ActionLifecycleManager::OnTerminal(const Slot& slot, Token token) {
  const auto state = slots_.find(slot);
  if (state != slots_.end()) {
    state->second.requests.erase(token);
  }
}

bool ActionLifecycleManager::IsCurrentFeedback(const Slot& slot, Token token) const {
  const auto state = slots_.find(slot);
  if (state == slots_.end() || state->second.latest_token != token) {
    return false;
  }
  const auto& requests = state->second.requests;
  const auto entry = requests.find(token);
  return entry != requests.end() && !entry->second.status.revoke_requested;
}

std::optional<ActionLifecycleManager::Status> ActionLifecycleManager::GetStatus(
    const Slot& slot, Token token) const {
  const auto state = slots_.find(slot);
  if (state == slots_.end()) {
    return std::nullopt;
  }
  const auto& requests = state->second.requests;
  const auto entry = requests.find(token);
  if (entry == requests.end()) {
    return std::nullopt;
  }
  return entry->second.status;
}

bool ActionLifecycleManager::HasControlledWait(const Slot& slot) const {
  const auto state = slots_.find(slot);
  if (state == slots_.end()) {
    return false;
  }
  for (const auto& [_, request] : state->second.requests) {
    if (request.status.controlled_wait()) {
      return true;
    }
  }
  return false;
}

void ActionLifecycleManager::Revoke(const Slot& slot, Token token, SlotState& state) {
  const auto entry = state.requests.find(token);
  if (entry == state.requests.end() || entry->second.status.revoke_requested) {
    return;
  }
  auto& request = entry->second;
  request.status.revoke_requested = true;
  invalidate_(slot, token);
  CancelIfReady(slot, token, request);
}

void ActionLifecycleManager::CancelIfReady(const Slot& slot, Token token, Request& request) {
  auto& status = request.status;
  if (status.revoke_requested && request.handle && !status.cancel_reply) {
    status.cancel_reply = CancelReply::kUnresolved;
    cancel_(slot, token, request.handle);
  }
}

}  // namespace robot_tasks
