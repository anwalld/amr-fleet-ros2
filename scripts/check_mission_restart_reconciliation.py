"""Exercise the durable mission index and old-goal reconciliation on real ROS nodes."""

import argparse
from contextlib import ExitStack
import ctypes
import os
from pathlib import Path
import shlex
import struct
import subprocess
import time

import rclpy
from rclpy.action import ActionServer, CancelResponse
from rclpy.executors import SingleThreadedExecutor
from robot_interfaces.action import NavigateSequence
from robot_interfaces.msg import RobotState
from robot_interfaces_business.srv import CancelWorkflow, GetOperatorSnapshot, SubmitOrder
from robot_interfaces_fleet.srv import (
    ControlRemoteFleetTask,
    ListRemoteTasks,
    SubmitFleetStationTask,
    UpdateFleetRobotState,
    UpdateRemoteTaskState,
)
from robot_interfaces_mission.srv import (
    CancelQueuedMission, CancelStationOrderBatch, EnqueueMission, ListTrafficReservations,
    PreemptMission, ReleaseMissionDispatchHold, ReprioritizeQueuedMission, RequestRouteSegment,
)
from std_srvs.srv import Trigger


def watch_checkpoint(directory, cleanup):
    create, moved_to, overflow = 0x100, 0x80, 0x4000
    libc = ctypes.CDLL(None, use_errno=True)
    fd = libc.inotify_init1(os.O_NONBLOCK | os.O_CLOEXEC)
    assert fd >= 0, os.strerror(ctypes.get_errno())
    cleanup.callback(os.close, fd)
    assert libc.inotify_add_watch(fd, os.fsencode(directory), create | moved_to) >= 0, directory

    def drain():
        drafts = replacements = 0
        while True:
            try:
                events = os.read(fd, 65536)
            except BlockingIOError:
                return drafts, replacements
            offset = 0
            while offset < len(events):
                _, mask, _, length = struct.unpack_from("=iIII", events, offset)
                offset += 16
                name = events[offset:offset + length].rstrip(b"\0")
                offset += length
                assert not mask & overflow, "inotify queue overflow"
                drafts += bool(mask & create and name == b"mission-v1.new")
                replacements += bool(mask & moved_to and name == b"mission-v1")

    return drain


class Probe:
    def __init__(self, primary, navigation, stations, output):
        self.runner = primary
        self.navigation = navigation
        self.stations = stations
        self.output = output
        self.node = rclpy.create_node("mission_restart_reconciliation_probe")
        self.children = ExitStack()
        self.state = ""

    def close(self):
        self.children.close()
        self.node.destroy_node()

    @staticmethod
    def stop(child):
        if child.poll() is None:
            child.terminate()
            try:
                child.wait(timeout=5)
            except subprocess.TimeoutExpired:
                child.kill()
                child.wait()

    def launch(self, executable, label, **parameters):
        arguments = [str(executable), "--ros-args"]
        for key, value in parameters.items():
            arguments += ["-p", f"{key}:={value}"]
        with (self.output / f"{label}.log").open("w", encoding="utf-8") as stream:
            child = subprocess.Popen(arguments, stdout=stream, stderr=stream)
        self.children.callback(self.stop, child)
        return child

    def call(self, name, service=Trigger, request=None):
        client = self.node.create_client(service, name)
        try:
            assert client.wait_for_service(timeout_sec=8), name
            future = client.call_async(request or service.Request())
            rclpy.spin_until_future_complete(self.node, future, timeout_sec=6)
            assert future.done() and future.result() is not None, name
            return future.result()
        finally:
            self.node.destroy_client(client)

    def wait(self, predicate, seconds=8):
        deadline = time.monotonic() + seconds
        while time.monotonic() < deadline:
            rclpy.spin_once(self.node, timeout_sec=0.05)
            if predicate():
                return
        raise AssertionError("condition timed out", self.state)

    def run_dispatcher(self):
        checkpoint = self.output / "dispatcher"
        arguments = dict(robot_id="dispatcher", fleet_size=1,
                         station_file=self.stations, restart_checkpoint_path=checkpoint,
                         autostart="false", return_to_dock_on_low_battery="false")
        runner = self.launch(self.runner, "dispatcher-first", **arguments)

        agent_queries = []

        def reply(request, response):
            agent_queries.append((request.operation, request.revision))
            response.success = request.revision in (12, 13)
            response.task_id = request.task_id
            response.execution_id = request.execution_id
            response.revision = request.revision
            response.latest_revision = request.revision
            response.result = "PAUSED" if response.success else "UNKNOWN"
            response.message = "confirmed by original agent" if response.success else "not recorded"
            return response

        control = ControlRemoteFleetTask
        self.node.create_service(control, "/v2/remote_task_control/robot_1", reply)
        alive = self.call("/v2/update_fleet_robot_state", UpdateFleetRobotState,
                          UpdateFleetRobotState.Request(robot_id="robot_1", state="available",
                              update_state=True, update_current_station_id=True,
                              current_station_id="park_1"))
        assert alive.success, alive
        assigned = self.call("/v2/submit_fleet_station_task", SubmitFleetStationTask,
                             SubmitFleetStationTask.Request(task_id="reboot_remote",
                               pickup_station="receiving", dropoff_station="assembly",
                               required_capability="transport"))
        assert assigned.success and assigned.assigned_robot_id == "robot_1", assigned
        update = self.call("/v2/update_remote_task_state", UpdateRemoteTaskState,
                           UpdateRemoteTaskState.Request(task_id="reboot_remote", state="PAUSED"))
        assert update.success, update
        key = dict(task_id="reboot_remote", execution_id=281, revision=12)
        original = self.call("/v2/control_remote_fleet_task", control,
                             control.Request(operation=control.Request.QUERY, **key))
        assert original.success and original.result == "PAUSED", original
        self.stop(runner)
        self.launch(self.runner, "dispatcher-restarted", **arguments)
        found = self.call("/v2/list_remote_tasks", ListRemoteTasks)
        assert found.success and found.task_ids == ["reboot_remote"]
        assert found.assigned_robot_ids == ["robot_1"] and found.states == ["PAUSED"], found
        claim = self.call("/v2/list_remote_tasks", ListRemoteTasks,
                          ListRemoteTasks.Request(robot_id="robot_1", state="DISPATCHED_REMOTE"))
        assert not claim.success and not claim.task_ids, claim
        known = self.call("/v2/control_remote_fleet_task", control, control.Request(**key))
        assert known == original and agent_queries == [(control.Request.QUERY, 12)], known
        missing_local = self.call("/v2/control_remote_fleet_task", control,
                                  control.Request(**dict(key, revision=13)))
        assert missing_local.success and missing_local.result == "PAUSED", missing_local
        changed = dict(key, revision=14)
        unknown = self.call("/v2/control_remote_fleet_task", control, control.Request(**changed))
        assert not unknown.success and unknown.result == "RECOVERY_REQUIRED", unknown
        resume = self.call("/v2/control_remote_fleet_task", control,
                           control.Request(operation=control.Request.RESUME, **changed))
        assert not resume.success and resume.result == "RECOVERY_REQUIRED", resume
        assert agent_queries == [(control.Request.QUERY, revision) for revision in (12, 13, 14)]
        print("dispatcher: original assignment, persisted and live receipts recovered; motion writes blocked")

    def run_d16(self):
        checkpoint = self.output / "runner"
        profile = self.output / "active.yaml"
        goals = "".join(f"  - x: {i}.0\n    y: 0.0\n    yaw: 0.0\n" for i in range(1, 40))
        profile.write_text("mission_id: active_before_restart\nframe_id: map\nloop: false\ngoals:\n"
                           + goals, encoding="utf-8")
        queued = self.output / "queued.yaml"
        queued.write_text(profile.read_text().replace("active_before_restart", "queued_before_restart"),
                          encoding="utf-8")
        self.state = ""

        def observe(message):
            self.state = message.state

        self.node.create_subscription(RobotState, "/mission_runner/state", observe, 10)
        self.launch(self.navigation, "nav", use_nav2_action="false", use_waypoint_follower="false")
        arguments = dict(mission_file=profile, restart_checkpoint_path=checkpoint,
                         autostart="false", preflight_enabled="false",
                         return_to_dock_on_low_battery="false")
        runner = self.launch(self.runner, "runner-first", **arguments)
        assert self.call("/start_mission_profile").success
        self.wait(lambda: self.state == "RUNNING")
        next_mission = self.call("/v2/enqueue_mission_profile", EnqueueMission,
                                 EnqueueMission.Request(mission_file=str(queued), priority=42))
        assert next_mission.success, next_mission
        assert self.call("/pause_mission_profile").success
        self.wait(lambda: self.state == "PAUSED")
        self.stop(runner)
        self.launch(self.runner, "runner-restarted", **arguments)

        def observed():
            result = self.call("/v2/get_mission_restart_state")
            return result if "observed_goal_state=PAUSE_ACKNOWLEDGED" in result.message else None

        self.wait(observed)
        report = self.call("/v2/get_mission_restart_state")
        assert report.success and 'mission="active_before_restart"' in report.message, report
        assert 'queued="queued_before_restart" 42' in report.message, report
        assert 'pause_mask=1' in report.message, report
        assert not self.call("/start_mission_profile").success
        direct = self.call("/v2/request_route_segment", RequestRouteSegment,
                           RequestRouteSegment.Request(robot_id="other", to_station="receiving"))
        assert not direct.granted and not direct.queued, direct
        (self.output / "recovered-state.txt").write_text(report.message + "\n", encoding="utf-8")
        print("D16: original live UUID and pause rechecked, pending queue recovered, dispatch held")


    def run_rollback(self):
        checkpoint = self.output / "rollback"
        active = self.output / "active.yaml"
        queued = self.output / "queued.yaml"
        contender = self.output / "contender.yaml"
        mission = ("mission_id: {name}\nframe_id: map\nloop: false\ngoals:\n" +
                   "".join(f"  - x: {i}.0\n    y: 0.0\n    yaw: 0.0\n" for i in range(1, 40)))
        for path in (active, queued, contender):
            path.write_text(mission.format(name=path.stem), encoding="utf-8")

        controls = []

        def control(name):
            def reply(_request, response):
                controls.append(name)
                response.success = True
                return response
            self.node.create_service(Trigger, f"/rollback_{name}", reply)

        control("pause")
        control("cancel")
        self.launch(self.navigation, "rollback-nav", use_nav2_action="false",
                    use_waypoint_follower="false")
        self.launch(self.runner, "rollback-runner", mission_file=active, dock_mission_file=contender,
                    station_file=self.stations, restart_checkpoint_path=checkpoint,
                    autostart="false", preflight_enabled="false", auto_start_queue="false",
                    return_to_dock_on_low_battery="false",
                    pause_service_name="/rollback_pause", cancel_service_name="/rollback_cancel")

        def snapshot():
            return self.call("/v2/get_operator_snapshot", GetOperatorSnapshot)

        assert self.call("/start_mission_profile").success
        self.wait(lambda: snapshot().mission_state == "RUNNING")
        initial = self.call("/v2/enqueue_mission_profile", EnqueueMission,
                            EnqueueMission.Request(mission_file=str(queued), priority=11))
        assert initial.success and initial.queue_size == 1, initial
        before = snapshot()
        assert before.active_mission_id == "active" and not before.paused, before
        assert before.queued_mission_ids == ["queued"], before
        committed = checkpoint / "mission-v1"
        baseline = committed.read_bytes()
        draft = checkpoint / "mission-v1.new"
        draft.mkdir()
        try:
            cancel = self.call("/v2/cancel_queued_mission", CancelQueuedMission,
                               CancelQueuedMission.Request(mission_id="queued"))
            assert not cancel.success and cancel.queue_size == 1 and "persist" in cancel.message, cancel
            enqueue = self.call("/v2/enqueue_mission_profile", EnqueueMission,
                                EnqueueMission.Request(mission_file=str(contender), start_if_idle=True))
            assert not enqueue.success and enqueue.queue_size == 1 and "persist" in enqueue.message, enqueue
            preempt = self.call("/v2/preempt_mission_profile", PreemptMission,
                                PreemptMission.Request(mission_file=str(contender), priority=15))
            assert not preempt.success and preempt.queue_size == 1 and "persist" in preempt.message, preempt
            dock = self.call("/return_to_dock")
            assert not dock.success and "cannot persist mission restart state" in dock.message, dock
            pause = self.call("/pause_mission_profile")
            assert not pause.success and "persist" in pause.message, pause
            after = snapshot()
            assert after.queued_mission_ids == before.queued_mission_ids, after
            assert after.queued_priorities == before.queued_priorities, after
            assert after.active_mission_id == before.active_mission_id, after
            assert after.mission_state == "RUNNING" and not after.paused, after
            assert not controls, controls
            assert committed.read_bytes() == baseline, "failed writes changed the committed checkpoint"
        finally:
            draft.rmdir()

        accepted = self.call("/pause_mission_profile")
        assert accepted.success, accepted
        self.wait(lambda: controls == ["pause"])
        assert snapshot().paused
        print("PASS rollback: cancel, enqueue, preempt, dock and pause rejected; queue, motion and checkpoint preserved")

    def run_cancel_atomic(self):
        cases = ("queued-id", "active-id", "workflow", "batch", "preempt", "busy-dock", "cancel", "direct-dock")
        for case in cases:
            for fail in (True, False):
                label = f"{case}-{'failure' if fail else 'success'}"
                with ExitStack() as fixture:
                    self.cancel_atomic_fixture(case, fail, label, fixture)
                self.wait(lambda: not any(name == "/v2/get_operator_snapshot"
                                          for name, _ in self.node.get_service_names_and_types()))
        print("PASS cancel-atomic: all atomic persistence cases passed")

    def cancel_atomic_fixture(self, case, fail, label, fixture):
        busy = case not in ("queued-id", "direct-dock")
        paused = case in ("active-id", "cancel")
        next_goal = case in ("preempt", "busy-dock")
        prefix = {"workflow": "station_sequence_atomic_step_", "batch": "station_order_batch_atomic_order_"}
        active_id = prefix.get(case, "") + "active"
        queued_id = prefix.get(case, "") + "queued"
        checkpoint = self.output / label
        active, queued, dock = (self.output / f"{label}-{name}.yaml" for name in ("active", "queued", "dock"))
        for x, (path, mission_id) in enumerate(((active, active_id), (queued, queued_id), (dock, "dock")), 1):
            path.write_text(f"mission_id: {mission_id}\nframe_id: map\nloop: false\n"
                            f"goals:\n  - x: {x}.0\n    y: 0.0\n    yaw: 0.0\n", encoding="utf-8")
        nav = rclpy.create_node("atomic_navigation")
        fixture.callback(nav.destroy_node)
        actions = SingleThreadedExecutor()
        actions.add_node(nav)
        fixture.callback(actions.shutdown)
        goals, cancels = [], []

        def cancel(handle):
            cancels.append(handle)
            return CancelResponse.ACCEPT

        def finish(handle):
            if handle.is_cancel_requested:
                handle.canceled()
                return NavigateSequence.Result()
            handle.succeed()
            return NavigateSequence.Result(success=True)

        server = ActionServer(nav, NavigateSequence, "/navigate_sequence", finish,
                              handle_accepted_callback=goals.append, cancel_callback=cancel)
        fixture.callback(server.destroy)
        runner = self.launch(self.runner, label, mission_file=active, dock_mission_file=dock,
                             station_file=self.stations, restart_checkpoint_path=checkpoint,
                             autostart="false", auto_start_queue="false", preflight_enabled="false",
                             localization_pause_on_lost="false", return_to_dock_on_low_battery="false",
                             traffic_reservation_mode="whole_route", estimate_use_nav2_path="false")
        fixture.callback(self.stop, runner)

        def snapshot():
            return self.call("/v2/get_operator_snapshot", GetOperatorSnapshot)

        def hold(**token):
            service = ReleaseMissionDispatchHold
            return self.call("/v2/release_mission_dispatch_hold", service, service.Request(**token))

        def resources():
            observed = self.call("/v2/list_traffic_reservations", ListTrafficReservations)
            assert observed.success, observed
            return dict(zip(observed.resource_ids, observed.owner_ids))

        def reached(state, mission_id):
            actions.spin_once(timeout_sec=0.05)
            observed = snapshot()
            return observed.mission_state == state and observed.active_mission_id == mission_id

        if busy:
            assert self.call("/start_mission_profile").success
            self.wait(lambda: reached("RUNNING", active_id))
        if paused:
            assert self.call("/pause_mission_profile").success
        if case == "queued-id":
            order = self.call("/v2/submit_order", SubmitOrder, SubmitOrder.Request(
                order_id="atomic", order_type="station_transport", priority=11,
                payload_json="pickup_station=receiving;dropoff_station=assembly;"
                             "start_if_idle=false;preempt_current=false"))
            assert order.accepted, order
            queued_id = order.mission_id
        elif case in ("active-id", "workflow", "batch"):
            assert self.call("/v2/enqueue_mission_profile", EnqueueMission, EnqueueMission.Request(
                mission_file=str(queued), priority=11)).success
        before, token, occupied = snapshot(), hold(), resources()
        assert before.mission_active == busy and before.paused == paused and token.success and not token.held
        assert before.active_mission_id == active_id and len(goals) == int(busy)
        assert bool(occupied) == (case == "queued-id"), occupied
        routes = {
            "queued-id": ("cancel_queued_mission", CancelQueuedMission, dict(mission_id=queued_id)),
            "active-id": ("cancel_queued_mission", CancelQueuedMission, dict(mission_id=active_id, cancel_active=True)),
            "workflow": ("cancel_workflow", CancelWorkflow, dict(order_id="atomic", cancel_active=True)),
            "batch": ("cancel_station_order_batch", CancelStationOrderBatch, dict(batch_id="atomic", cancel_active=True)),
            "preempt": ("preempt_mission_profile", PreemptMission, dict(mission_file=str(dock), priority=15)),
        }
        name, service, fields = routes.get(case, (None, Trigger, {}))
        endpoint = f"/v2/{name}" if name else ("/cancel_mission_profile" if case == "cancel" else "/return_to_dock")
        request = service.Request(**fields)
        committed = checkpoint / "mission-v1"
        drain = watch_checkpoint(checkpoint, fixture)
        baseline = committed.read_bytes()
        if fail:
            (checkpoint / "mission-v1.new").mkdir()
        drain()
        response = self.call(endpoint, service, request)
        if fail:
            assert not response.success and "cannot persist mission restart state" in response.message, response
            current = hold()
            assert current.success and current.held and current.hold_generation == token.hold_generation + 1, current
            if case in ("queued-id", "preempt"):
                again = self.call(endpoint, service, request)
                assert not again.success and again.message == response.message, again
                assert hold() == current, again
            if case == "queued-id":
                assert token.candidate_mission_id == current.candidate_mission_id == queued_id
                assert token.queue_sequence == current.queue_sequence
                rejected = hold(mission_id=queued_id, queue_sequence=token.queue_sequence,
                                hold_generation=token.hold_generation)
                assert not rejected.success and rejected.held and "candidate changed" in rejected.message, rejected
            actions.spin_once(timeout_sec=0.05)
            assert snapshot() == before and resources() == occupied
            assert not cancels and len(goals) == int(busy)
            assert committed.read_bytes() == baseline and drain() == (0, 0)
            return

        assert response.success and drain() == (1, 1) and committed.read_bytes() != baseline, response
        expected_queue = ["dock"] if next_goal else (list(before.queued_mission_ids) if case == "active-id" else [])
        after = snapshot()
        assert list(after.queued_mission_ids) == expected_queue and not after.paused, after
        current = hold()
        assert current.success and current.held == paused and current.hold_generation == token.hold_generation + paused
        assert not resources()
        if case == "queued-id":
            assert not after.mission_active and after.active_mission_id == active_id and not goals and not cancels
            return
        if case == "direct-dock":
            assert after.mission_state == "STARTING" and after.active_mission_id == "dock", after
            assert shlex.split(committed.read_text().splitlines()[1])[1:3] == ["dock", ""]
            self.wait(lambda: reached("RUNNING", "dock"))
            uuid = bytes(goals[0].goal_id.uuid).hex()
            assert shlex.split(committed.read_text().splitlines()[1])[1:3] == ["dock", uuid]
            assert drain() == (1, 1)
        else:
            self.wait(lambda: reached("CANCELING", active_id) and cancels)
            assert len(goals) == 1 and cancels == goals
        if next_goal:
            unchanged = self.call("/v2/reprioritize_queued_mission", ReprioritizeQueuedMission,
                                  ReprioritizeQueuedMission.Request(mission_id="dock", priority=after.queued_priorities[0]))
            assert unchanged.success and drain() == (0, 0), unchanged
        goals[0].execute()
        if next_goal:
            self.wait(lambda: reached("RUNNING", "dock"))
        else:
            self.wait(lambda: reached("CANCELED" if busy else "FINISHED", active_id if busy else "dock"))
        positions = [goal.request.goals[0].pose.position.x for goal in goals]
        assert positions == ([1, 3] if next_goal else [1] if busy else [3])
        final_hold = hold()
        assert (final_hold.held, final_hold.hold_generation) == (current.held, current.hold_generation)
        assert cancels == (goals[:1] if busy else [])
        final = snapshot()
        events = list(zip(final.recent_event_mission_ids, final.recent_event_states))
        assert events.count((active_id, "CANCELED") if busy else ("dock", "FINISHED")) == 1, events


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case", choices=("d16", "dispatcher", "rollback", "cancel-atomic"))
    parser.add_argument("runner", type=Path)
    parser.add_argument("navigation", type=Path)
    parser.add_argument("stations", type=Path)
    parser.add_argument("output", type=Path)
    args = parser.parse_args()
    args.output.mkdir(parents=True, exist_ok=False)
    rclpy.init()
    probe = Probe(args.runner, args.navigation, args.stations, args.output)
    try:
        if args.case == "d16":
            probe.run_d16()
        elif args.case == "dispatcher":
            probe.run_dispatcher()
        elif args.case == "cancel-atomic":
            probe.run_cancel_atomic()
        else:
            probe.run_rollback()
    finally:
        probe.close()
        rclpy.shutdown()


if __name__ == "__main__":
    main()
