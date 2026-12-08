#include "robot_tasks/action_lifecycle_manager.hpp"

#include <algorithm>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

using Manager = robot_tasks::ActionLifecycleManager;
using Reply = Manager::CancelReply;

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

struct Fixture {
  using RequestId = std::pair<Manager::Slot, Manager::Token>;

  struct Cancellation {
    RequestId request;
    Manager::GoalHandle handle;
  };

  std::vector<RequestId> invalidations;
  std::vector<Cancellation> cancellations;
  Manager manager{
      [this](const Manager::Slot& slot, Manager::Token token, const Manager::GoalHandle& handle) {
        const RequestId request{slot, token};
        Require(std::find(invalidations.begin(), invalidations.end(), request) != invalidations.end(),
                "generation must be invalidated before issuing cancel");
        RequireWait(slot, token, Reply::kUnresolved);
        cancellations.push_back({request, handle});
      },
      [this](const Manager::Slot& slot, Manager::Token token) {
        const auto status = manager.GetStatus(slot, token);
        Require(status && status->revoke_requested, "revoke must be recorded before invalidation");
        Require(!manager.IsCurrentFeedback(slot, token), "feedback must already be invalid");
        invalidations.emplace_back(slot, token);
      }};

  void RequireWait(const Manager::Slot& slot, Manager::Token token, Reply reply) const {
    const auto status = manager.GetStatus(slot, token);
    Require(status && status->controlled_wait() && status->cancel_reply == reply,
            "request must remain in controlled wait with the matching cancel state");
  }
};

void TestLateHalt() {
  Fixture fixture;
  auto& manager = fixture.manager;
  const Manager::Slot slot = "navigate";
  const auto token = manager.StartRequest(slot);
  manager.HaltSlot(slot);
  manager.HaltSlot(slot);
  const auto waiting = manager.GetStatus(slot, token);
  Require(waiting && waiting->controlled_wait() && !waiting->cancel_reply,
          "halt before acceptance must retain a revoked request awaiting its handle");
  Require(fixture.invalidations.size() == 1 && fixture.cancellations.empty(),
          "repeated halt must invalidate once and wait for the handle");

  const auto handle = std::make_shared<int>(1);
  manager.OnGoalResponse(slot, token, handle);
  manager.OnGoalResponse(slot, token, std::make_shared<int>(2));
  manager.HaltSlot(slot);
  Require(fixture.cancellations.size() == 1 && fixture.cancellations.front().handle == handle,
          "late acceptance must cancel the original handle exactly once without a successor");
  Require(fixture.invalidations.size() == 1, "late acceptance must not invalidate again");
  manager.OnTerminal(slot, token);
  manager.OnGoalResponse(slot, token, handle);
  Require(!manager.GetStatus(slot, token) && !manager.IsCurrentFeedback(slot, token),
          "the true terminal must clear the request and leave feedback invalid");
  Require(fixture.cancellations.size() == 1, "a response after cleanup must be ignored");
}

void TestReverseReplies() {
  Fixture fixture;
  auto& manager = fixture.manager;
  const Manager::Slot slot = "navigate";
  const Manager::Slot other_slot = "dock";
  const auto old_token = manager.StartRequest(slot);
  const auto other_token = manager.StartRequest(other_slot);
  const auto new_token = manager.StartRequest(slot);
  Require(new_token > old_token, "tokens must increase per slot");
  Require(manager.IsCurrentFeedback(other_slot, other_token), "replacement must stay within its slot");

  const auto new_handle = std::make_shared<int>(2);
  const auto old_handle = std::make_shared<int>(1);
  manager.OnGoalResponse(slot, new_token, new_handle);
  Require(fixture.cancellations.empty(), "the current handle must not be cancelled on acceptance");
  manager.OnGoalResponse(slot, old_token, old_handle);
  Require(fixture.cancellations.size() == 1 && fixture.cancellations[0].handle == old_handle,
          "the old response must only cancel the old handle");
  manager.OnCancelReply(slot, old_token, Reply::kRejected);
  fixture.RequireWait(slot, old_token, Reply::kRejected);
  Require(manager.IsCurrentFeedback(slot, new_token) && !manager.IsCurrentFeedback(slot, old_token),
          "old acceptance and cancellation replies must preserve new feedback ownership");

  manager.HaltSlot(slot);
  Require(fixture.cancellations.size() == 2 && fixture.cancellations[1].handle == new_handle,
          "halting the new request must cancel its already-known handle immediately");
  manager.OnTerminal(slot, old_token);
  Require(!manager.GetStatus(slot, old_token), "old terminal must clear the old request");
  fixture.RequireWait(slot, new_token, Reply::kUnresolved);
  manager.OnTerminal(slot, new_token);
  Require(!manager.GetStatus(slot, new_token), "the new request must clear on its own terminal");

  const auto rejected_token = manager.StartRequest(slot);
  Require(rejected_token > new_token, "cleanup must preserve the slot token counter");
  manager.HaltSlot(slot);
  manager.OnGoalResponse(slot, rejected_token, {});
  Require(!manager.GetStatus(slot, rejected_token) && fixture.cancellations.size() == 2,
          "a rejected goal must clear its record without sending cancel");
}

void TestControlledWait() {
  for (const auto reply : {Reply::kRejected, Reply::kUnresolved, Reply::kAccepted}) {
    Fixture fixture;
    auto& manager = fixture.manager;
    const Manager::Slot slot = "navigate";
    const auto token = manager.StartRequest(slot);
    manager.OnGoalResponse(slot, token, std::make_shared<int>(1));
    manager.OnCancelReply(slot, token, Reply::kAccepted);
    const auto active = manager.GetStatus(slot, token);
    Require(active && !active->cancel_reply, "a reply before issuing cancel must be ignored");
    manager.HaltSlot(slot);
    manager.OnCancelReply(slot, token, reply);
    manager.OnCancelReply("dock", token, Reply::kAccepted);
    manager.OnCancelReply(slot, token + 1, Reply::kAccepted);
    manager.OnTerminal("dock", token);
    manager.OnTerminal(slot, token + 1);
    fixture.RequireWait(slot, token, reply);
    Require(!manager.IsCurrentFeedback(slot, token), "revoked feedback must stay invalid");
    manager.HaltSlot(slot);
    Require(fixture.cancellations.size() == 1, "controlled wait must not redispatch cancel on halt");

    if (reply == Reply::kUnresolved) {
      manager.OnCancelReply(slot, token, Reply::kAccepted);
      fixture.RequireWait(slot, token, Reply::kAccepted);
    }
    manager.OnTerminal(slot, token);
    Require(!manager.GetStatus(slot, token), "matching terminal must clear controlled wait");
  }
}

void TestStaleCancelReplyAfterTerminal() {
  Fixture fixture;
  auto& manager = fixture.manager;
  const Manager::Slot slot = "navigate";

  const auto old_token = manager.StartRequest(slot);
  manager.OnGoalResponse(slot, old_token, std::make_shared<int>(1));
  manager.HaltSlot(slot);
  Require(manager.HasControlledWait(slot), "revoked goal must enter controlled wait");

  // Old goal reaches terminal before its cancel reply arrives.
  manager.OnTerminal(slot, old_token);
  Require(!manager.HasControlledWait(slot), "terminal must clear controlled wait");
  Require(!manager.GetStatus(slot, old_token), "terminal must erase old request");

  // New goal starts and becomes active.
  const auto new_token = manager.StartRequest(slot);
  Require(new_token > old_token, "new token must strictly advance");
  manager.OnGoalResponse(slot, new_token, std::make_shared<int>(2));
  Require(manager.IsCurrentFeedback(slot, new_token), "new goal must own feedback");
  Require(!manager.HasControlledWait(slot), "new active goal must not be in controlled wait");

  // Stale cancel failure/unresolved replies for the already-terminated old goal must be ignored
  // and return false so callers do not seal the active new goal's motion epoch.
  Require(!manager.OnCancelReply(slot, old_token, Reply::kRejected),
          "stale rejected cancel reply after terminal must return false");
  Require(!manager.OnCancelReply(slot, old_token, Reply::kUnresolved),
          "stale unresolved cancel reply after terminal must return false");
  Require(!manager.HasControlledWait(slot),
          "stale cancel reply must not trigger controlled wait for new goal");
  Require(manager.IsCurrentFeedback(slot, new_token),
          "stale cancel reply must not invalidate new goal feedback");
  const auto new_status = manager.GetStatus(slot, new_token);
  Require(new_status && !new_status->controlled_wait() && !new_status->cancel_reply,
          "new goal status must remain unaffected by stale old cancel reply");
}

}  // namespace

int main() {
  struct Scenario {
    const char* name;
    void (*run)();
  };
  const Scenario scenarios[] = {
      {"late_halt", TestLateHalt},
      {"reverse_replies", TestReverseReplies},
      {"controlled_wait", TestControlledWait},
      {"stale_cancel_reply_after_terminal", TestStaleCancelReplyAfterTerminal},
  };
  for (const auto& scenario : scenarios) {
    try {
      scenario.run();
      std::cout << "PASS " << scenario.name << '\n';
    } catch (const std::exception& error) {
      std::cerr << "FAIL " << scenario.name << ": " << error.what() << '\n';
      return EXIT_FAILURE;
    }
  }
  return EXIT_SUCCESS;
}
