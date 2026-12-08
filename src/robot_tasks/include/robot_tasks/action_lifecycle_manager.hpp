#pragma once

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace robot_tasks {

// 调用方串行送入事件。回调可查询状态，后续事件须等当前调用返回后再送入。
class ActionLifecycleManager {
 public:
  using Slot = std::string;
  using Token = std::uint64_t;
  using GoalHandle = std::shared_ptr<void>;
  using CancelCallback = std::function<void(const Slot&, Token, const GoalHandle&)>;
  using InvalidateCallback = std::function<void(const Slot&, Token)>;

  enum class CancelReply { kUnresolved, kRejected, kAccepted };

  struct Status {
    bool revoke_requested = false;
    // 发出取消时置为 kUnresolved，未发出时为空。
    std::optional<CancelReply> cancel_reply;

    // 撤销登记后停等，直到同一请求终止或确认未受理。
    bool controlled_wait() const { return revoke_requested; }
  };

  // 两个回调均须提供并正常返回。取消未决或拒绝通过 OnCancelReply 送入。
  ActionLifecycleManager(CancelCallback cancel, InvalidateCallback invalidate);
  ActionLifecycleManager(const ActionLifecycleManager&) = delete;
  ActionLifecycleManager& operator=(const ActionLifecycleManager&) = delete;

  // 返回槽内的新 token。若前一个请求尚未结束，登记撤销并保留其记录。
  Token StartRequest(const Slot& slot);
  void HaltSlot(const Slot& slot);

  // 空句柄表示未受理。每个请求只处理首个目标响应。
  void OnGoalResponse(const Slot& slot, Token token, GoalHandle handle);
  // 仅当 token 仍在 requests 中且取消状态由 kUnresolved 迁移时返回 true。
  bool OnCancelReply(const Slot& slot, Token token, CancelReply reply);
  void OnTerminal(const Slot& slot, Token token);

  bool IsCurrentFeedback(const Slot& slot, Token token) const;
  std::optional<Status> GetStatus(const Slot& slot, Token token) const;
  bool HasControlledWait(const Slot& slot) const;

 private:
  struct Request {
    Status status;
    GoalHandle handle;
  };

  struct SlotState {
    // 即使请求清理完毕也保留计数，防止迟到事件匹配后续请求。
    Token latest_token = 0;
    std::unordered_map<Token, Request> requests;
  };

  void Revoke(const Slot& slot, Token token, SlotState& state);
  void CancelIfReady(const Slot& slot, Token token, Request& request);

  CancelCallback cancel_;
  InvalidateCallback invalidate_;
  std::unordered_map<Slot, SlotState> slots_;
};

}  // namespace robot_tasks
