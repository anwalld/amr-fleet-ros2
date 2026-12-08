#include "robot_tasks/async_mission_bt_executor.hpp"

#include <optional>
#include <stdexcept>
#include <utility>

#include "behaviortree_cpp/action_node.h"

namespace robot_tasks {
namespace {

using ActionResult = AsyncMissionBtExecutor::ActionResult;

class MissionAction : public BT::StatefulActionNode {
 public:
  MissionAction(const std::string& name, const BT::NodeConfig& config,
                ActionLifecycleManager& manager, ActionLifecycleManager::Slot slot,
                AsyncMissionBtExecutor::StartAction start,
                AsyncMissionBtExecutor::ReadResult read_result)
      : BT::StatefulActionNode(name, config),
        manager_(manager),
        slot_(std::move(slot)),
        start_(std::move(start)),
        read_result_(std::move(read_result)) {}

  static BT::PortsList providedPorts() { return {}; }

 private:
  BT::NodeStatus onStart() override {
    // ReactiveSequence 会复位子节点的 BT 状态，单次动作仍保留原 token。
    if (token_) {
      return outcome_;
    }
    token_ = manager_.StartRequest(slot_);
    start_(*token_);
    return onRunning();
  }

  BT::NodeStatus onRunning() override {
    switch (read_result_(*token_)) {
      case ActionResult::kPending:
        break;
      case ActionResult::kSucceeded:
        outcome_ = BT::NodeStatus::SUCCESS;
        break;
      case ActionResult::kFailed:
        outcome_ = BT::NodeStatus::FAILURE;
        break;
    }
    return outcome_;
  }

  void onHalted() override {
    manager_.HaltSlot(slot_);
    outcome_ = BT::NodeStatus::FAILURE;
  }

  ActionLifecycleManager& manager_;
  const ActionLifecycleManager::Slot slot_;
  AsyncMissionBtExecutor::StartAction start_;
  AsyncMissionBtExecutor::ReadResult read_result_;
  std::optional<ActionLifecycleManager::Token> token_;
  BT::NodeStatus outcome_ = BT::NodeStatus::RUNNING;
};

BT::Tree CreateTree(ActionLifecycleManager& manager, ActionLifecycleManager::Slot slot,
                    AsyncMissionBtExecutor::Precondition precondition,
                    AsyncMissionBtExecutor::StartAction start,
                    AsyncMissionBtExecutor::ReadResult read_result) {
  if (!precondition || !start || !read_result) {
    throw std::invalid_argument("AsyncMissionBtExecutor requires all callbacks");
  }

  BT::BehaviorTreeFactory factory;
  factory.registerSimpleCondition(
      "MissionPrecondition", [precondition = std::move(precondition)](BT::TreeNode&) {
        return precondition() ? BT::NodeStatus::SUCCESS : BT::NodeStatus::FAILURE;
      });
  factory.registerNodeType<MissionAction>("MissionAction", std::ref(manager), std::move(slot),
                                          std::move(start), std::move(read_result));
  return factory.createTreeFromText(R"(
<root BTCPP_format="4" main_tree_to_execute="AsyncMission">
  <BehaviorTree ID="AsyncMission">
    <ReactiveSequence>
      <MissionPrecondition/>
      <MissionAction/>
    </ReactiveSequence>
  </BehaviorTree>
</root>
)");
}

}  // namespace

AsyncMissionBtExecutor::AsyncMissionBtExecutor(ActionLifecycleManager& manager,
                                               ActionLifecycleManager::Slot slot,
                                               Precondition precondition, StartAction start,
                                               ReadResult read_result)
    : tree_(CreateTree(manager, std::move(slot), std::move(precondition), std::move(start),
                       std::move(read_result))) {}

BT::NodeStatus AsyncMissionBtExecutor::Tick() {
  return tree_.tickOnce();
}

}  // namespace robot_tasks
