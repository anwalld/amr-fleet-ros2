#!/usr/bin/env bash
# 取消与 FollowWaypoints 暂停竞态（acceptance-suite-rework design D13）。self：真节点 + 假 Nav2。
#   1. 等待受理时暂停：目标一被受理就被取消；
#   2. 恢复：重发；
#   3. 暂停时取消没生效：一直重发到生效；
#   4. /cancel_mission：Nav2 目标被取消，序列以 ABORTED + "sequence cancelled" 结束，节点不退出；
#   5. 节点还能接下一个目标并跑完；
#   6. 标准 action 取消仍以 CANCELED 结束。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
source "${SCRIPT_DIR}/robot_wait.sh"
set +u
source "${ROOT_DIR}/install/setup.bash"
set -u

export ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-$((RANDOM % 120 + 40))}"
WORK="$(mktemp -d /tmp/robot_nav_cancel.XXXXXX)"
EVENTS="${WORK}/events"
FEEDBACK="${WORK}/send_goal.log"
touch "${EVENTS}"
PIDS=()
cleanup() {
  local status=$?
  # 退不掉的进程（假 Nav2 或被测节点）会被点名，用例判失败。
  if ! stop_process_groups ${PIDS[@]+"${PIDS[@]}"} && [[ ${status} -eq 0 ]]; then
    status=1
  fi
  if [[ ${status} -eq 0 ]]; then
    rm -rf "${WORK}"
  else
    cat "${EVENTS}" >&2 || true
    echo "preserving logs in ${WORK}" >&2
  fi
  exit "${status}"
}
trap cleanup EXIT

wait_event() {
  local deadline=$((SECONDS + 20))
  until rg -q "^$1 x=1\.0$" "${EVENTS}"; do
    if (( SECONDS >= deadline )); then
      echo "fake Nav2 never saw '$1 x=1.0'" >&2
      exit 1
    fi
    sleep 0.2
  done
  echo "ok: $1"
}
expect_no_event() {
  if rg -q "^$1 " "${EVENTS}"; then
    echo "unexpected fake Nav2 event '$1'" >&2
    exit 1
  fi
}
trigger() {
  local out
  out="$(service_response "${ROS2_CALL_TIMEOUT:-30}" "$1" std_srvs/srv/Trigger "{}")"
  expect_eq "$1 success" "$(resp_scalar success <<<"${out}")" True
}

setsid python3 "${SCRIPT_DIR}/fake_nav2_action.py" "${WORK}" follow_waypoints > "${WORK}/fake.log" 2>&1 &
PIDS+=("$!")
setsid ros2 run robot_tasks navigate_sequence_server_node --ros-args -p use_nav2_action:=false \
  > "${WORK}/server.log" 2>&1 &
PIDS+=("$!")
wait_action_type /follow_waypoints "nav2_msgs/action/FollowWaypoints" 20 "${WORK}/wait.err"
wait_action_type /navigate_sequence "robot_interfaces/action/NavigateSequence" 20 "${WORK}/wait.err"
for svc in /pause_mission /resume_mission /cancel_mission; do
  wait_service_type "${svc}" "std_srvs/srv/Trigger" 20 "${WORK}/wait.err"
done

send_goal() {
  PYTHONUNBUFFERED=1 setsid timeout 90 ros2 action send_goal /navigate_sequence \
    robot_interfaces/action/NavigateSequence \
    "{goals: [{header: {frame_id: map}, pose: {position: {x: 1.0}, orientation: {w: 1.0}}}]}" \
    > "$1" 2>&1 &
  GOAL_PID=$!
  PIDS+=("${GOAL_PID}")
}

# 1. 等待受理时暂停
touch "${WORK}/delay"
send_goal "${FEEDBACK}"
wait_event "received 1"
trigger /pause_mission
expect_no_event "accepted 1"
rm "${WORK}/delay"
wait_event "accepted 1"
wait_event "canceled 1"

# 2. 恢复后重发
trigger /resume_mission
wait_event "accepted 2"

# 3. 取消没生效就一直重发
touch "${WORK}/reject_cancel"
trigger /pause_mission
deadline=$((SECONDS + 20))
until (( $(rg -c "^cancel_rejected 2 " "${EVENTS}" || echo 0) >= 2 )); do
  if (( SECONDS >= deadline )); then
    echo "cancel was not repeated while paused" >&2
    exit 1
  fi
  sleep 0.2
done
rm "${WORK}/reject_cancel"
wait_event "canceled 2"
trigger /resume_mission
wait_event "accepted 3"

# 4. 经服务取消（退出码因结果状态而异，只看输出）
trigger /cancel_mission
wait_event "canceled 3"
wait "${GOAL_PID}" || true
rg -q "Goal finished with status: ABORTED" "${FEEDBACK}"
rg -q "message: sequence cancelled" "${FEEDBACK}"
if rg -q "terminate called" "${WORK}/server.log"; then
  echo "navigate sequence server crashed on cancel" >&2
  exit 1
fi
echo "ok: cancel service ended the sequence"

# 5. 节点还活着
send_goal "${WORK}/second.log"
wait_event "accepted 4"
touch "${WORK}/finish"
wait_event "succeeded 4"
wait "${GOAL_PID}"
rg -q "Goal finished with status: SUCCEEDED" "${WORK}/second.log"
echo "ok: server accepted the next goal"

# 6. 标准 action 取消：直接调取消服务（全零 ID = 取消全部），不依赖 CLI 对 SIGINT 的处理
rm "${WORK}/finish"
send_goal "${WORK}/third.log"
wait_event "accepted 5"
out="$(service_response "${ROS2_CALL_TIMEOUT:-30}" /navigate_sequence/_action/cancel_goal action_msgs/srv/CancelGoal "{}")"
echo "${out}"
wait_event "canceled 5"
wait "${GOAL_PID}" || true
rg -q "Goal finished with status: CANCELED" "${WORK}/third.log"
if rg -q "terminate called" "${WORK}/server.log"; then
  echo "navigate sequence server crashed on action cancel" >&2
  exit 1
fi

# 7 & 8. P1-2 生命周期受控停等覆盖（FollowWaypoints 与 NavigateToPose 双入口）：
#   - 取消回执被拒时，父目标结束后保持受控停等并拒绝下一目标，直至子目标终态回调抵达；
#   - 取消后迟到受理的子目标阻塞下一目标并自动补发取消，终态后放行下一目标。
stop_process_groups ${PIDS[@]+"${PIDS[@]}"}
PIDS=()

run_child_lifecycle_probe() {
  local mode="$1"
  local probe_work="${WORK}/lifecycle_${mode}"
  mkdir -p "${probe_work}"
  touch "${probe_work}/events"

  setsid python3 "${SCRIPT_DIR}/fake_nav2_action.py" "${probe_work}" "${mode}" \
    > "${probe_work}/fake.log" 2>&1 &
  local fake_pid=$!
  PIDS+=("${fake_pid}")

  if [[ "${mode}" == "navigate_to_pose" ]]; then
    setsid ros2 run robot_tasks navigate_sequence_server_node --ros-args \
      -p use_waypoint_follower:=false -p use_nav2_action:=true -p child_cancel_wait_timeout_ms:=600 \
      > "${probe_work}/server.log" 2>&1 &
  else
    setsid ros2 run robot_tasks navigate_sequence_server_node --ros-args \
      -p use_waypoint_follower:=true -p use_nav2_action:=false -p child_cancel_wait_timeout_ms:=600 \
      > "${probe_work}/server.log" 2>&1 &
  fi
  local srv_pid=$!
  PIDS+=("${srv_pid}")

  timeout 45 python3 - "${probe_work}" "${mode}" <<'PY'
import pathlib, sys, time
import rclpy
from rclpy.action import ActionClient
from geometry_msgs.msg import PoseStamped
from robot_interfaces.action import NavigateSequence

work = pathlib.Path(sys.argv[1])
mode = sys.argv[2]
events = work / "events"

def has_event(prefix):
    return any(line.startswith(prefix + " ") for line in events.read_text().splitlines())

def wait_event(prefix, timeout_s=15.0):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        if has_event(prefix):
            return
        time.sleep(0.05)
    raise SystemExit(f"{mode}: timed out waiting for '{prefix}'; events=\n{events.read_text()}")

rclpy.init()
node = rclpy.create_node(f"p1_2_lifecycle_probe_{mode}")
client = ActionClient(node, NavigateSequence, "/navigate_sequence")
if not client.wait_for_server(timeout_sec=15.0):
    raise SystemExit(f"{mode}: /navigate_sequence unavailable")

def make_goal():
    g = NavigateSequence.Goal()
    p = PoseStamped()
    p.header.frame_id = "map"
    p.pose.position.x = 1.0
    p.pose.orientation.w = 1.0
    g.goals.append(p)
    return g

def send_goal():
    fut = client.send_goal_async(make_goal())
    deadline = time.time() + 10.0
    while time.time() < deadline and not fut.done():
        rclpy.spin_once(node, timeout_sec=0.05)
    if not fut.done():
        raise SystemExit(f"{mode}: send_goal timeout")
    return fut.result()

# A: cancel rejected -> controlled wait blocks next goal until child finishes.
gh1 = send_goal()
assert gh1 and gh1.accepted, f"{mode}: goal 1 rejected"
wait_event("accepted 1")

(work / "reject_cancel").touch()
gh1.cancel_goal_async()
res1 = gh1.get_result_async()
deadline = time.time() + 10.0
while time.time() < deadline and not res1.done():
    rclpy.spin_once(node, timeout_sec=0.05)
assert res1.done(), f"{mode}: parent goal 1 did not finish"
wait_event("cancel_rejected 1")

gh2 = send_goal()
assert gh2 is not None and not gh2.accepted, f"{mode}: goal 2 accepted while child cancel rejected"

(work / "reject_cancel").unlink()
(work / "finish").touch()
wait_event("succeeded 1")
time.sleep(0.2)
rclpy.spin_once(node, timeout_sec=0.1)

gh3 = send_goal()
assert gh3 and gh3.accepted, f"{mode}: goal 3 rejected after child terminal"
wait_event("succeeded 2")
res3 = gh3.get_result_async()
deadline = time.time() + 10.0
while time.time() < deadline and not res3.done():
    rclpy.spin_once(node, timeout_sec=0.05)
assert res3.done(), f"{mode}: goal 3 result timeout"
(work / "finish").unlink()

# B: late goal acceptance after parent cancel -> blocks next goal & auto-cancels late child.
(work / "delay").touch()
gh4 = send_goal()
assert gh4 and gh4.accepted, f"{mode}: goal 4 rejected"
wait_event("received 3")
gh4.cancel_goal_async()
res4 = gh4.get_result_async()
deadline = time.time() + 10.0
while time.time() < deadline and not res4.done():
    rclpy.spin_once(node, timeout_sec=0.05)
assert res4.done(), f"{mode}: parent goal 4 did not finish"

gh5 = send_goal()
assert gh5 is not None and not gh5.accepted, f"{mode}: goal 5 accepted during pending late child"

(work / "delay").unlink()
wait_event("accepted 3")
wait_event("canceled 3")
time.sleep(0.2)
rclpy.spin_once(node, timeout_sec=0.1)

(work / "finish").touch()
gh6 = send_goal()
assert gh6 and gh6.accepted, f"{mode}: goal 6 rejected after late child canceled"
wait_event("succeeded 4")
res6 = gh6.get_result_async()
deadline = time.time() + 10.0
while time.time() < deadline and not res6.done():
    rclpy.spin_once(node, timeout_sec=0.05)
assert res6.done(), f"{mode}: goal 6 result timeout"

node.destroy_node()
rclpy.shutdown()
print(f"ok: child lifecycle probe passed ({mode})")
PY

  stop_process_groups "${fake_pid}" "${srv_pid}"
  PIDS=()
}

run_child_lifecycle_probe navigate_to_pose
run_child_lifecycle_probe follow_waypoints

echo "navigate sequence cancel passed"
