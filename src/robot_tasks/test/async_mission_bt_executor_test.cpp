#include "robot_tasks/async_mission_bt_executor.hpp"

#include <cstdlib>
#include <exception>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using Executor = robot_tasks::AsyncMissionBtExecutor;
using Manager = robot_tasks::ActionLifecycleManager;
using Result = Executor::ActionResult;
using Status = BT::NodeStatus;
using RequestId = std::pair<Manager::Slot, Manager::Token>;

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void TestPreconditionLossWithLateHandle() {
  struct Cancellation {
    RequestId request;
    Manager::GoalHandle handle;
  };

  std::vector<RequestId> invalidations;
  std::vector<Cancellation> cancellations;
  Manager manager{
      [&](const Manager::Slot& slot, Manager::Token token, const Manager::GoalHandle& handle) {
        cancellations.push_back({{slot, token}, handle});
      },
      [&](const Manager::Slot& slot, Manager::Token token) {
        invalidations.emplace_back(slot, token);
      }};

  const Manager::Slot slot = "navigate";
  bool precondition = false;
  std::vector<Manager::Token> starts;
  std::vector<Manager::Token> reads;
  {
    Executor executor{
        manager, slot, [&] { return precondition; },
        [&](Manager::Token token) { starts.push_back(token); },
        [&](Manager::Token token) {
          reads.push_back(token);
          return Result::kPending;
        }};

    Require(executor.Tick() == Status::FAILURE && starts.empty() && reads.empty(),
            "a false precondition must prevent action start and polling");
    precondition = true;
    Require(executor.Tick() == Status::RUNNING, "first eligible tick must run the pending action");
    Require(starts.size() == 1, "first eligible tick must start exactly one request");
    const auto token = starts.front();
    Require(manager.IsCurrentFeedback(slot, token), "start must dispatch the manager's token");

    const auto first_read_count = reads.size();
    Require(executor.Tick() == Status::RUNNING, "the next tick must keep the action running");
    Require(starts.size() == 1 && reads.size() == first_read_count + 1,
            "the running tick must poll once without another start");
    for (const auto read_token : reads) {
      Require(read_token == token, "every poll must use the original start token");
    }

    const auto read_count = reads.size();
    precondition = false;
    Require(executor.Tick() == Status::FAILURE, "precondition loss must fail the root tick");
    const auto revoked = manager.GetStatus(slot, token);
    Require(revoked && revoked->revoke_requested && !revoked->cancel_reply,
            "the root tick must revoke the original request before its handle arrives");
    Require(invalidations == std::vector<RequestId>{{slot, token}} && cancellations.empty(),
            "halt must invalidate once and wait for the handle before sending cancel");
    Require(starts.size() == 1 && reads.size() == read_count,
            "the failing precondition must prevent further dispatch and polling");
  }

  // 树退出后，迟到响应仍由长寿命管理器按原 token 处理。
  const auto token = starts.front();
  const auto original_handle = std::make_shared<int>(1);
  manager.OnGoalResponse(slot, token, original_handle);
  manager.OnGoalResponse(slot, token, std::make_shared<int>(2));
  Require(cancellations.size() == 1 && cancellations.front().request == RequestId{slot, token} &&
              cancellations.front().handle == original_handle,
          "late acceptance must cancel the original handle exactly once despite a duplicate");
  Require(starts.size() == 1 && invalidations == std::vector<RequestId>{{slot, token}},
          "late acceptance must neither start a successor nor invalidate the original again");
}

void TestExplicitResult(Result terminal, Status expected) {
  Manager manager{[](const Manager::Slot&, Manager::Token, const Manager::GoalHandle&) {},
                  [](const Manager::Slot&, Manager::Token) {}};
  const Manager::Slot slot = "navigate";
  Manager::Token started_token = 0;
  Result result = Result::kPending;
  Executor executor{
      manager, slot, [] { return true; },
      [&](Manager::Token token) { started_token = token; },
      [&](Manager::Token token) {
        Require(token == started_token, "the result must be read for the started token");
        return result;
      }};

  Require(executor.Tick() == Status::RUNNING && started_token != 0,
          "the action must start and wait for its explicit result");
  manager.OnGoalResponse(slot, started_token, std::make_shared<int>(1));
  Require(executor.Tick() == Status::RUNNING, "an accepted handle does not complete the action");
  manager.OnTerminal(slot, started_token);
  Require(!manager.GetStatus(slot, started_token) && executor.Tick() == Status::RUNNING,
          "absence of a lifecycle record does not provide an action result");
  result = terminal;
  Require(executor.Tick() == expected, "the root must report the explicit result for the token");
}

}  // namespace

int main() {
  try {
    TestPreconditionLossWithLateHandle();
    std::cout << "PASS precondition_loss_with_late_handle\n";
    TestExplicitResult(Result::kSucceeded, Status::SUCCESS);
    TestExplicitResult(Result::kFailed, Status::FAILURE);
    std::cout << "PASS explicit_action_results\n";
  } catch (const std::exception& error) {
    std::cerr << "FAIL async_mission_bt_executor: " << error.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
