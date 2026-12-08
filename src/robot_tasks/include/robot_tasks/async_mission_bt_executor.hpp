#pragma once

#include <functional>

#include "behaviortree_cpp/bt_factory.h"
#include "robot_tasks/action_lifecycle_manager.hpp"

namespace robot_tasks {

// 一棵树执行一次动作。首次启动后，本实例不会再为该槽分配 token。
class AsyncMissionBtExecutor {
 public:
  enum class ActionResult { kPending, kSucceeded, kFailed };

  using Precondition = std::function<bool()>;
  using StartAction = std::function<void(ActionLifecycleManager::Token)>;
  using ReadResult = std::function<ActionResult(ActionLifecycleManager::Token)>;

  // 本实例独占该槽的启动权。调用方串行 tick、销毁树和送入管理器事件。
  // 回调须非阻塞、正常返回，且不得重入执行器或写入管理器事件。
  // 调用方以原 token 保存明确的动作结果，并独立转发管理器事件。
  // 管理器及其回调上下文须比树及可能迟到的事件存活更久。
  AsyncMissionBtExecutor(ActionLifecycleManager& manager, ActionLifecycleManager::Slot slot,
                         Precondition precondition, StartAction start, ReadResult read_result);
  AsyncMissionBtExecutor(const AsyncMissionBtExecutor&) = delete;
  AsyncMissionBtExecutor& operator=(const AsyncMissionBtExecutor&) = delete;

  BT::NodeStatus Tick();

 private:
  BT::Tree tree_;
};

}  // namespace robot_tasks
