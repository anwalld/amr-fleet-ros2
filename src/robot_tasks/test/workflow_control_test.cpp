#include "robot_tasks/workflow_control.hpp"

#include <gtest/gtest.h>

namespace robot_tasks {
namespace {

QueuedMission MakeQueuedMission(const std::string& mission_id) {
  QueuedMission mission;
  mission.profile.mission_id = mission_id;
  mission.mission_file = mission_id + ".yaml";
  return mission;
}

MissionEvent MakeEvent(const std::string& mission_id, const std::string& state) {
  MissionEvent event;
  event.mission_id = mission_id;
  event.state = state;
  return event;
}

}  // namespace

TEST(WorkflowControlTest, PlanWorkflowCancel_RemovesQueuedAndRequestsActiveCancel) {
  WorkflowCancelRequest request;
  request.order_id = "order_42";
  request.cancel_active = true;
  request.queue = {
      MakeQueuedMission("station_order_fleet_order_42_step_0"),
      MakeQueuedMission("delivery_other"),
      MakeQueuedMission("facility_action_order_42_step_1"),
  };
  request.active.active = true;
  request.active.mission_id = "station_sequence_order_42_step_2";

  const auto decision = PlanWorkflowCancel(request);

  ASSERT_TRUE(decision.success);
  EXPECT_TRUE(decision.active_cancel_requested);
  EXPECT_EQ(
      decision.canceled_mission_ids,
      (std::vector<std::string>{
          "station_order_fleet_order_42_step_0",
          "facility_action_order_42_step_1",
          "station_sequence_order_42_step_2"}));
  ASSERT_EQ(decision.remaining_queue.size(), 1U);
  EXPECT_EQ(decision.remaining_queue[0].profile.mission_id, "delivery_other");
  EXPECT_EQ(decision.message, "canceled workflow order_42 mission_count=3");
}

TEST(WorkflowControlTest, PlanWorkflowCancel_NoMatches_ReturnsStableFailure) {
  WorkflowCancelRequest request;
  request.order_id = "missing";
  request.cancel_active = true;
  request.queue = {MakeQueuedMission("delivery_other")};
  request.active.active = true;
  request.active.mission_id = "station_sequence_order_42_step_0";

  const auto decision = PlanWorkflowCancel(request);

  EXPECT_FALSE(decision.success);
  EXPECT_FALSE(decision.active_cancel_requested);
  EXPECT_TRUE(decision.canceled_mission_ids.empty());
  ASSERT_EQ(decision.remaining_queue.size(), 1U);
  EXPECT_EQ(decision.message, "workflow has no queued or active mission: missing");
}

TEST(WorkflowControlTest, PlanWorkflowPause_QueuesOrderAndActivePause) {
  WorkflowPauseRequest request;
  request.order_id = "order_42";
  request.pause_active = true;
  request.queue = {MakeQueuedMission("station_order_fleet_order_42_step_0")};
  request.active.active = true;
  request.active.mission_id = "facility_action_order_42_step_1";

  const auto decision = PlanWorkflowPause(request);

  ASSERT_TRUE(decision.success);
  EXPECT_TRUE(decision.active_pause_requested);
  EXPECT_TRUE(decision.runner_paused);
  EXPECT_TRUE(decision.clear_queue_start_requested);
  EXPECT_EQ(
      decision.affected_mission_ids,
      (std::vector<std::string>{
          "station_order_fleet_order_42_step_0",
          "facility_action_order_42_step_1"}));
  EXPECT_EQ(decision.paused_order_ids.count("order_42"), 1U);
}

TEST(WorkflowControlTest, PlanWorkflowResume_RemovesPausedOrderAndStartsIdleQueue) {
  WorkflowResumeRequest request;
  request.order_id = "order_42";
  request.queue = {MakeQueuedMission("station_sequence_order_42_step_0")};
  request.paused_order_ids = {"order_42"};

  const auto decision = PlanWorkflowResume(request);

  ASSERT_TRUE(decision.success);
  EXPECT_FALSE(decision.active_resume_requested);
  EXPECT_TRUE(decision.queue_running);
  EXPECT_TRUE(decision.queue_start_requested);
  EXPECT_EQ(decision.paused_order_ids.count("order_42"), 0U);
  EXPECT_EQ(decision.affected_mission_ids,
            (std::vector<std::string>{"station_sequence_order_42_step_0"}));
}

TEST(WorkflowControlTest, PlanWorkflowResume_ActivePausedWorkflowRequestsResume) {
  WorkflowResumeRequest request;
  request.order_id = "order_42";
  request.resume_active = true;
  request.active.active = true;
  request.active.paused = true;
  request.active.mission_id = "facility_action_order_42_step_0";

  const auto decision = PlanWorkflowResume(request);

  ASSERT_TRUE(decision.success);
  EXPECT_TRUE(decision.active_resume_requested);
  EXPECT_FALSE(decision.runner_paused);
  EXPECT_FALSE(decision.queue_running);
  EXPECT_EQ(decision.affected_mission_ids,
            (std::vector<std::string>{"facility_action_order_42_step_0"}));
}

TEST(WorkflowControlTest, BuildWorkflowStatusSnapshot_ReportsPausedBeforeRunning) {
  WorkflowStatusRequest request;
  request.order_id = "order_42";
  request.current_state = "RUNNING";
  request.queue = {MakeQueuedMission("station_order_fleet_order_42_step_1")};
  request.active.active = true;
  request.active.mission_id = "station_sequence_order_42_step_0";
  request.paused_order_ids = {"order_42"};
  request.events = {MakeEvent("facility_action_order_42_step_2", "FINISHED")};

  const auto snapshot = BuildWorkflowStatusSnapshot(request);

  ASSERT_TRUE(snapshot.success);
  EXPECT_TRUE(snapshot.paused);
  EXPECT_EQ(snapshot.state, "PAUSED");
  EXPECT_EQ(snapshot.running_mission_id, "station_sequence_order_42_step_0");
  ASSERT_EQ(snapshot.queued_mission_ids.size(), 1U);
  ASSERT_EQ(snapshot.finished_mission_ids.size(), 1U);
  EXPECT_EQ(snapshot.total_steps, 3);
  EXPECT_EQ(snapshot.finished_steps, 1);
  EXPECT_EQ(snapshot.queued_steps, 1);
}

TEST(WorkflowControlTest, BuildWorkflowStatusSnapshot_AllFinishedReportsFinished) {
  WorkflowStatusRequest request;
  request.order_id = "order_42";
  request.events = {
      MakeEvent("station_order_fleet_order_42_step_0", "FINISHED"),
      MakeEvent("station_sequence_order_42_step_1", "FINISHED"),
  };

  const auto snapshot = BuildWorkflowStatusSnapshot(request);

  ASSERT_TRUE(snapshot.success);
  EXPECT_EQ(snapshot.state, "FINISHED");
  EXPECT_EQ(snapshot.total_steps, 2);
  EXPECT_EQ(snapshot.finished_steps, 2);
}

TEST(WorkflowControlTest, OverlappingWorkflowNames_AAndAStepB_StayIsolatedAcrossLifecycle) {
  auto make_owned = [](const std::string& mission_id, const std::string& workflow_order_id) {
    QueuedMission m = MakeQueuedMission(mission_id);
    m.profile.workflow_order_id = workflow_order_id;
    return m;
  };

  const std::vector<QueuedMission> queue = {
      make_owned("station_order_fleet_A_step_0", "A"),
      make_owned("station_order_fleet_A_step_B_step_0", "A_step_B"),
  };

  WorkflowPauseRequest pause_req;
  pause_req.order_id = "A";
  pause_req.pause_active = true;
  pause_req.queue = queue;
  pause_req.active.active = true;
  pause_req.active.mission_id = "station_sequence_A_step_B_step_1";
  pause_req.active.workflow_order_id = "A_step_B";
  const auto pause_dec = PlanWorkflowPause(pause_req);
  ASSERT_TRUE(pause_dec.success);
  EXPECT_FALSE(pause_dec.active_pause_requested);
  EXPECT_EQ(pause_dec.affected_mission_ids,
            (std::vector<std::string>{"station_order_fleet_A_step_0"}));

  const auto dispatch = PopNextRunnableMission(queue, pause_dec.paused_order_ids);
  ASSERT_TRUE(dispatch.success);
  ASSERT_TRUE(dispatch.mission.has_value());
  EXPECT_EQ(dispatch.mission->profile.mission_id, "station_order_fleet_A_step_B_step_0");

  WorkflowResumeRequest resume_req;
  resume_req.order_id = "A";
  resume_req.resume_active = true;
  resume_req.queue = queue;
  resume_req.paused_order_ids = pause_dec.paused_order_ids;
  resume_req.active.active = true;
  resume_req.active.paused = true;
  resume_req.active.mission_id = "station_sequence_A_step_B_step_1";
  resume_req.active.workflow_order_id = "A_step_B";
  const auto resume_dec = PlanWorkflowResume(resume_req);
  ASSERT_TRUE(resume_dec.success);
  EXPECT_FALSE(resume_dec.active_resume_requested);
  EXPECT_EQ(resume_dec.affected_mission_ids,
            (std::vector<std::string>{"station_order_fleet_A_step_0"}));

  WorkflowCancelRequest cancel_req;
  cancel_req.order_id = "A";
  cancel_req.cancel_active = true;
  cancel_req.queue = queue;
  cancel_req.active.active = true;
  cancel_req.active.mission_id = "station_sequence_A_step_B_step_1";
  cancel_req.active.workflow_order_id = "A_step_B";
  const auto cancel_dec = PlanWorkflowCancel(cancel_req);
  ASSERT_TRUE(cancel_dec.success);
  EXPECT_FALSE(cancel_dec.active_cancel_requested);
  EXPECT_EQ(cancel_dec.canceled_mission_ids,
            (std::vector<std::string>{"station_order_fleet_A_step_0"}));
  ASSERT_EQ(cancel_dec.remaining_queue.size(), 1U);
  EXPECT_EQ(cancel_dec.remaining_queue[0].profile.mission_id,
            "station_order_fleet_A_step_B_step_0");
}

}  // namespace robot_tasks
