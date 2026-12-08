#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
source "${SCRIPT_DIR}/robot_wait.sh"

# 夜跑互斥锁检查：与 run_acceptance_baseline.sh 一致，仅在正式夜跑持锁父进程调用下放行，
# 否则遇 ~/.robot-nightly.lock 被持有时立即拒接避免抢锁。
NIGHTLY_LOCK_FILE="${NIGHTLY_LOCK_FILE:-${HOME}/.robot-nightly.lock}"
check_nightly_lock() {
  command -v flock >/dev/null 2>&1 || return 0
  if [[ "${ROBOT_NIGHTLY_LOCK_HELD:-0}" == "1" ]]; then
    if [[ ! "${ROBOT_NIGHTLY_LOCK_OWNER:-}" =~ ^[0-9]+$ ]] || ! kill -0 "${ROBOT_NIGHTLY_LOCK_OWNER}" 2>/dev/null; then
      echo "拒绝运行：ROBOT_NIGHTLY_LOCK_HELD=1 但 ROBOT_NIGHTLY_LOCK_OWNER 无效或进程未存活" >&2
      exit 75
    fi
    if flock -n "${NIGHTLY_LOCK_FILE}" true 2>/dev/null; then
      echo "拒绝运行：ROBOT_NIGHTLY_LOCK_HELD=1 但未检测到有效夜跑锁 ${NIGHTLY_LOCK_FILE}" >&2
      exit 75
    fi
    return 0
  fi
  if [[ -e "${NIGHTLY_LOCK_FILE}" ]] && ! flock -n "${NIGHTLY_LOCK_FILE}" true 2>/dev/null; then
    echo "nightly lock held (${NIGHTLY_LOCK_FILE}); refusing to run check_motion_epoch_and_health_latch.sh" >&2
    exit 75
  fi
}
check_nightly_lock

set +u
source "${ROOT_DIR}/install/setup.bash"
set -u

export ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-$((RANDOM % 200 + 20))}"

LOG_DIR="$(mktemp -d /tmp/robot_motion_epoch_latch.XXXXXX)"
PIDS=()

cleanup() {
  local status=$?
  if ! stop_process_groups ${PIDS[@]+"${PIDS[@]}"} && [[ ${status} -eq 0 ]]; then
    status=1
  fi
  if [[ ${status} -eq 0 ]]; then
    rm -rf "${LOG_DIR}"
  else
    echo "preserving logs in ${LOG_DIR}" >&2
  fi
  exit "${status}"
}
trap cleanup EXIT

start_bg() {
  local name="$1"
  shift
  setsid "$@" >"${LOG_DIR}/${name}.log" 2>&1 &
  PIDS+=("$!")
}

start_bg cmd_vel_mux ros2 run robot_teleop cmd_vel_mux_node
start_bg cmd_vel_gate ros2 run robot_teleop cmd_vel_safety_gate_node --ros-args \
  -p active_motion_epoch:=0 \
  -p allow_untagged_twist:=false
start_bg pure_pursuit ros2 run robot_path_tracking pure_pursuit_controller_node --ros-args \
  -p publish_stamped_cmd:=true \
  -p motion_epoch:=0 \
  -p target_speed:=0.40
start_bg nav_seq ros2 run robot_tasks navigate_sequence_server_node --ros-args \
  -p use_nav2_action:=false \
  -p use_waypoint_follower:=false \
  -p simulated_motion_enabled:=false
start_bg mission_runner ros2 launch robot_tasks mission_runner.launch.py \
  autostart:=false \
  return_to_dock_on_low_battery:=false

wait_topic_type /cmd_vel_stamped "robot_interfaces_navigation/msg/StampedMotionCommand" 20 \
  "${LOG_DIR}/wait_cmd_vel_stamped.err"
wait_topic_type /muxed_cmd_vel_stamped "robot_interfaces_navigation/msg/StampedMotionCommand" 20 \
  "${LOG_DIR}/wait_muxed_stamped.err"
wait_topic_type /cmd_vel "geometry_msgs/msg/Twist" 20 "${LOG_DIR}/wait_cmd_vel.err"
wait_action_type /navigate_sequence "robot_interfaces/action/NavigateSequence" 20 \
  "${LOG_DIR}/wait_nav_seq.err"
for svc in /pause_mission /resume_mission /cancel_mission; do
  wait_service_type "${svc}" "std_srvs/srv/Trigger" 20 "${LOG_DIR}/wait_${svc//\//_}.err"
done
wait_service_type /v2/submit_fleet_station_task \
  "robot_interfaces_fleet/srv/SubmitFleetStationTask" 20 \
  "${LOG_DIR}/wait_fleet_task.err"
wait_service_type /v3/preview_traffic_reservation_clear \
  "robot_interfaces_mission/srv/PreviewTrafficReservationClearV3" 20 \
  "${LOG_DIR}/wait_v3_preview.err"
wait_service_type /v3/clear_traffic_reservation_if_matches \
  "robot_interfaces_mission/srv/ClearTrafficReservationIfMatchesV3" 20 \
  "${LOG_DIR}/wait_v3_clear.err"

# 验证 /v3/preview_traffic_reservation_clear 与 /v3/clear_traffic_reservation_if_matches 签名与错误路径。
_v3_prev="$(service_response "${ROS2_CALL_TIMEOUT:-30}" /v3/preview_traffic_reservation_clear \
  robot_interfaces_mission/srv/PreviewTrafficReservationClearV3 \
  "{resource_id: 'route_node:nonexistent'}" | response_only)"
rg "found=False" <<<"${_v3_prev}"

_v3_clear="$(service_response "${ROS2_CALL_TIMEOUT:-30}" /v3/clear_traffic_reservation_if_matches \
  robot_interfaces_mission/srv/ClearTrafficReservationIfMatchesV3 \
  "{resource_id: 'route_node:nonexistent', expected_service_epoch: 0, expected_owner_id: '', verification_reason: ''}" \
  | response_only)"
rg "result=2" <<<"${_v3_clear}"

# 端到端验证：
#   1. 启动初始 motion_epoch=0 时门控阻断零速输出；
#   2. 派发 /navigate_sequence 目标后，由 navigate_sequence_server_node 先开安全门控再开追踪器，
#      真实 pure_pursuit_controller_node 产出有效代次 -> /cmd_vel_stamped -> /muxed_cmd_vel_stamped -> /cmd_vel；
#   3. /pause_mission 立即封住旧代次并输出零速，/resume_mission 分配更高代次恢复运动；
#   4. /system_health/speed_cap 从健康态断流至 TTL 过期后双消费者同时 fail-closed，
#      且连续 5 个新鲜正常恢复窗口后解除限速与派单阻塞；
#   5. /cancel_mission 封住旧代次且过时 motion_epoch 帧被门控归零。
timeout "${ROS2_CALL_TIMEOUT:-60}" python3 - <<'PY'
import time
import rclpy
from rclpy.action import ActionClient
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from geometry_msgs.msg import PoseStamped, Twist
from nav_msgs.msg import Odometry, Path
from robot_interfaces.action import NavigateSequence
from robot_interfaces_fleet.srv import SubmitFleetStationTask
from robot_interfaces_navigation.msg import HealthSpeedCap, StampedMotionCommand
from std_srvs.srv import Trigger

rclpy.init()
node = rclpy.create_node("motion_epoch_health_latch_probe")

odom_pub = node.create_publisher(Odometry, "/odom", 10)
path_pub = node.create_publisher(Path, "/reference_path", 1)
stamped_pub = node.create_publisher(StampedMotionCommand, "/cmd_vel_stamped", 10)
health_qos = QoSProfile(
    depth=10,
    reliability=ReliabilityPolicy.RELIABLE,
    durability=DurabilityPolicy.TRANSIENT_LOCAL,
)
health_pub = node.create_publisher(HealthSpeedCap, "/system_health/speed_cap", health_qos)

nav_client = ActionClient(node, NavigateSequence, "/navigate_sequence")
pause_client = node.create_client(Trigger, "/pause_mission")
resume_client = node.create_client(Trigger, "/resume_mission")
cancel_client = node.create_client(Trigger, "/cancel_mission")
order_client = node.create_client(SubmitFleetStationTask, "/v2/submit_fleet_station_task")

last_muxed_epoch = 0
last_cmd_x = None
max_cmd_x_window = 0.0
reset_window = False

def on_muxed(msg):
    global last_muxed_epoch
    last_muxed_epoch = msg.motion_epoch

def on_cmd(msg):
    global last_cmd_x, max_cmd_x_window
    last_cmd_x = msg.linear.x
    if msg.linear.x > max_cmd_x_window:
        max_cmd_x_window = msg.linear.x

sub_muxed = node.create_subscription(StampedMotionCommand, "/muxed_cmd_vel_stamped", on_muxed, 10)
sub_cmd = node.create_subscription(Twist, "/cmd_vel", on_cmd, 10)

def publish_tracker_inputs():
    stamp = node.get_clock().now().to_msg()
    odom = Odometry()
    odom.header.stamp = stamp
    odom.header.frame_id = "map"
    odom.pose.pose.orientation.w = 1.0
    odom_pub.publish(odom)

    path = Path()
    path.header.stamp = stamp
    path.header.frame_id = "map"
    for px in (0.0, 2.5, 5.0):
        p = PoseStamped()
        p.header = path.header
        p.pose.position.x = px
        p.pose.orientation.w = 1.0
        path.poses.append(p)
    path_pub.publish(path)

def spin_step(duration_s=0.05):
    publish_tracker_inputs()
    rclpy.spin_once(node, timeout_sec=duration_s)

def call_trigger(client, name):
    if not client.wait_for_service(timeout_sec=5.0):
        raise SystemExit(f"service {name} unavailable")
    fut = client.call_async(Trigger.Request())
    deadline = time.time() + 5.0
    while time.time() < deadline and not fut.done():
        spin_step(0.02)
    if not fut.done() or fut.result() is None or not fut.result().success:
        raise SystemExit(f"service {name} failed: {fut.result() if fut.done() else 'timeout'}")

def send_sequence(waypoints=25):
    if not nav_client.wait_for_server(timeout_sec=5.0):
        raise SystemExit("/navigate_sequence unavailable")
    goal = NavigateSequence.Goal()
    for i in range(waypoints):
        p = PoseStamped()
        p.header.frame_id = "map"
        p.pose.position.x = 1.0 + 0.1 * i
        p.pose.orientation.w = 1.0
        goal.goals.append(p)
    send_fut = nav_client.send_goal_async(goal)
    deadline = time.time() + 5.0
    while time.time() < deadline and not send_fut.done():
        spin_step(0.02)
    if not send_fut.done():
        raise SystemExit("send_goal timeout")
    gh = send_fut.result()
    if gh is None or not gh.accepted:
        raise SystemExit("navigate_sequence goal rejected")
    return gh

def wait_until(pred, timeout_s, err_msg):
    deadline = time.time() + timeout_s
    while time.time() < deadline:
        spin_step(0.05)
        if pred():
            return
    raise SystemExit(f"{err_msg} (last_muxed_epoch={last_muxed_epoch}, last_cmd_x={last_cmd_x})")

# 1. 启动未派发目标前：gate=0, tracker=0 -> /cmd_vel 保持零速（先等待 FastDDS 完成首帧发现）。
wait_until(
    lambda: last_cmd_x is not None,
    5.0,
    "phase0 timeout waiting for initial /cmd_vel",
)
for _ in range(6):
    spin_step(0.05)
if last_cmd_x is None or abs(last_cmd_x) > 1e-3 or last_muxed_epoch != 0:
    raise SystemExit(f"phase0 expected zero initial cmd: epoch={last_muxed_epoch}, cmd={last_cmd_x}")

# 2. 启动任务 -> 自动分配 motion_epoch >= 1 并驱动真实 tracker 输出速度。
gh1 = send_sequence(25)
wait_until(
    lambda: last_muxed_epoch >= 1 and last_cmd_x is not None and last_cmd_x >= 0.30,
    8.0,
    "phase1 failed: cross-node motion_epoch activation did not drive /cmd_vel",
)
epoch1 = last_muxed_epoch

# 3. 暂停 -> 立即封住旧代次并输出零速。
call_trigger(pause_client, "/pause_mission")
wait_until(
    lambda: last_cmd_x is not None and abs(last_cmd_x) < 1e-3,
    5.0,
    "phase2 failed: pause did not seal motion_epoch to zero",
)

# 4. 恢复 -> 分配严格更高新代次并恢复速度输出。
call_trigger(resume_client, "/resume_mission")
wait_until(
    lambda: last_muxed_epoch > epoch1 and last_cmd_x is not None and last_cmd_x >= 0.30,
    8.0,
    "phase3 failed: resume did not allocate higher motion_epoch",
)
epoch2 = last_muxed_epoch

# 5. P1-4：先发健康态 HealthSpeedCap（不降级），确认维持正常速度；随后断流至 TTL 过期，
#    验证门控切入保守限速且 mission_runner 拒接新远程订单。
now_ns = time.monotonic_ns()
sample_ns = now_ns
healthy_cap = HealthSpeedCap()
healthy_cap.monitor_generation = 1
healthy_cap.monitor_instance_id = "probe-healthy-1"
healthy_cap.msg_seq = 1
healthy_cap.valid_until_mono_ns = now_ns + 500_000_000
healthy_cap.max_linear_mps = 0.60
healthy_cap.max_angular_radps = 1.00
healthy_cap.stop_new_dispatch = False
healthy_cap.telemetry_stale = False
healthy_cap.healthy = True
healthy_cap.runq_sample_mono_ns = sample_ns
healthy_cap.net_sample_mono_ns = sample_ns
healthy_cap.reason = "healthy"
health_pub.publish(healthy_cap)

for _ in range(4):
    spin_step(0.05)
if last_cmd_x is None or last_cmd_x < 0.30:
    raise SystemExit(f"phase4 healthy state unexpectedly capped: cmd={last_cmd_x}")

while time.monotonic_ns() <= healthy_cap.valid_until_mono_ns + 250_000_000:
    spin_step(0.05)

max_cmd_x_window = 0.0
seen_fallback_after_expiry = False
exp_deadline = time.time() + 1.5
while time.time() < exp_deadline:
    spin_step(0.05)
    if last_cmd_x is not None and 0.05 <= last_cmd_x <= 0.16:
        seen_fallback_after_expiry = True

if not seen_fallback_after_expiry or max_cmd_x_window > 0.16:
    raise SystemExit(
        f"phase4 healthy TTL expiry fail-closed failed: seen={seen_fallback_after_expiry}, "
        f"max={max_cmd_x_window}"
    )

if not order_client.wait_for_service(timeout_sec=5.0):
    raise SystemExit("phase4 failed: /v2/submit_fleet_station_task unavailable")
req = SubmitFleetStationTask.Request()
req.task_id = "probe_blocked_after_healthy_expiry"
req.pickup_station = "pickup"
req.dropoff_station = "dropoff"
fut = order_client.call_async(req)
deadline = time.time() + 5.0
while time.time() < deadline and not fut.done():
    spin_step(0.02)
resp = fut.result() if fut.done() else None
if resp is None or resp.success or "/system_health/speed_cap" not in resp.message:
    raise SystemExit(f"phase4 dispatch block after healthy expiry failed: resp={resp}")

# 6. 连续 5 个新鲜正常恢复窗口解除锁存，恢复正常速度与派单准入。
for seq in range(2, 7):
    sample_ns += 100_000_000
    rec = HealthSpeedCap()
    rec.monitor_generation = 1
    rec.monitor_instance_id = "probe-healthy-1"
    rec.msg_seq = seq
    rec.valid_until_mono_ns = time.monotonic_ns() + 3_000_000_000
    rec.max_linear_mps = 0.60
    rec.max_angular_radps = 1.00
    rec.stop_new_dispatch = False
    rec.telemetry_stale = False
    rec.healthy = True
    rec.runq_sample_mono_ns = sample_ns
    rec.net_sample_mono_ns = sample_ns
    rec.reason = "recovered"
    health_pub.publish(rec)
    for _ in range(3):
        spin_step(0.03)

wait_until(
    lambda: last_cmd_x is not None and last_cmd_x >= 0.30,
    5.0,
    "phase5 recovery failed: 5 fresh healthy windows did not lift speed cap",
)

fut2 = order_client.call_async(req)
deadline = time.time() + 5.0
while time.time() < deadline and not fut2.done():
    spin_step(0.02)
resp2 = fut2.result() if fut2.done() else None
if resp2 is None or "/system_health/speed_cap" in resp2.message:
    raise SystemExit(f"phase5 dispatch still blocked after 5 recovery windows: resp={resp2}")

# 7. 取消任务 -> 封住旧代次并输出零速，且过时 epoch 注入被拦截归零。
call_trigger(cancel_client, "/cancel_mission")
res_fut = gh1.get_result_async()
wait_until(lambda: res_fut.done(), 5.0, "phase6 cancel result timeout")
wait_until(
    lambda: last_cmd_x is not None and abs(last_cmd_x) < 1e-3,
    5.0,
    "phase6 failed: cancel did not seal motion output to zero",
)

stale_cmd = StampedMotionCommand()
stale_cmd.motion_epoch = epoch2
stale_cmd.clock_domain = StampedMotionCommand.CLOCK_DOMAIN_MONOTONIC
stale_cmd.source_id = "pure_pursuit"
stale_cmd.twist.linear.x = 0.60
for _ in range(8):
    stale_cmd.stamp_ns = time.monotonic_ns()
    stamped_pub.publish(stale_cmd)
    spin_step(0.05)
    if last_cmd_x is None or abs(last_cmd_x) > 1e-3:
        raise SystemExit(f"phase6 stale motion_epoch leaked non-zero twist: {last_cmd_x}")

node.destroy_subscription(sub_muxed)
node.destroy_subscription(sub_cmd)
node.destroy_node()
rclpy.shutdown()
PY

# 阶段 8：真实 system_monitor_node 消费 320B Monitor 共享遥测页、降级发布 /system_health/speed_cap、
# 重启单调递增 monitor_generation（1 -> 2），以及不可写路径 fail-closed 零发布验证。
stop_process_groups ${PIDS[@]+"${PIDS[@]}"}
PIDS=()

SHM_FILE="${LOG_DIR}/edge_telemetry.shm"
GEN_FILE="${LOG_DIR}/monitor.gen"

timeout 30 python3 - "${SHM_FILE}" "${GEN_FILE}" "${LOG_DIR}" <<'PY'
import os, pathlib, signal, struct, subprocess, sys, time
import rclpy
from rclpy.qos import DurabilityPolicy, QoSProfile, ReliabilityPolicy
from robot_interfaces_navigation.msg import HealthSpeedCap

shm_path = pathlib.Path(sys.argv[1])
gen_path = pathlib.Path(sys.argv[2])
log_dir = pathlib.Path(sys.argv[3])

MAGIC = 0x4C4D544C
ABI_VERSION = 1
SIZE_BYTES = 320
FILE_BYTES = 4096
VALID_RUNQLAT = 1 << 0
VALID_CPU_MEM = 1 << 1
VALID_NIC0 = 1 << 2
NIC_VALID_ALL = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3)

def write_shm_page(seq, now_ns, runq_p99_us, rtt_us=500, retrans_ppm=0):
    buf = bytearray(FILE_BYTES)
    struct.pack_into(
        "<IHHIIQQIIIIQII",
        buf,
        0,
        MAGIC,
        ABI_VERSION,
        SIZE_BYTES,
        seq,
        VALID_RUNQLAT | VALID_CPU_MEM | VALID_NIC0,
        1001,
        now_ns,
        10,
        min(runq_p99_us, 1000),
        runq_p99_us,
        0,
        now_ns,
        200000,
        800000,
    )
    ifname = b"eth0".ljust(16, b"\x00")
    w0, w1 = struct.unpack("<QQ", ifname)
    struct.pack_into(
        "<QQQIIIIIIQQ",
        buf,
        64,
        w0,
        w1,
        now_ns,
        10,
        NIC_VALID_ALL,
        rtt_us,
        50,
        0,
        retrans_ppm,
        1000,
        1000,
    )
    shm_path.write_bytes(buf)

def start_sysmon(gen_file, log_name):
    cmd = [
        "ros2", "run", "robot_utils", "system_monitor_node", "--ros-args",
        "-p", f"edge_telemetry_shm_path:={shm_path}",
        "-p", f"monitor_generation_state_path:={gen_file}",
        "-p", "active_nic_name:=eth0",
        "-p", "evict_windows:=2",
        "-p", "recover_windows:=3",
        "-p", "publish_period_ms:=100",
    ]
    log_fp = open(log_dir / log_name, "wb")
    proc = subprocess.Popen(cmd, stdout=log_fp, stderr=subprocess.STDOUT, start_new_session=True)
    return proc, log_fp

def stop_proc(proc, log_fp):
    try:
        os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
    except ProcessLookupError:
        pass
    try:
        proc.wait(timeout=5)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(os.getpgid(proc.pid), signal.SIGKILL)
        except ProcessLookupError:
            pass
    log_fp.close()

write_shm_page(2, time.monotonic_ns(), runq_p99_us=500)

rclpy.init()
node = rclpy.create_node("sysmon_edge_telemetry_probe")
qos = QoSProfile(
    depth=10,
    reliability=ReliabilityPolicy.RELIABLE,
    durability=DurabilityPolicy.TRANSIENT_LOCAL,
)
received = []
sub = node.create_subscription(HealthSpeedCap, "/system_health/speed_cap", lambda m: received.append(m), qos)

# 1) First boot: monitor_generation == 1, healthy -> inject high runq_p99_us -> degraded.
p1, f1 = start_sysmon(gen_path, "sysmon_boot1.log")
try:
    deadline = time.time() + 8.0
    while time.time() < deadline and not any(m.monitor_generation == 1 and m.healthy for m in received):
        write_shm_page(2, time.monotonic_ns(), runq_p99_us=500)
        rclpy.spin_once(node, timeout_sec=0.05)
    if not any(m.monitor_generation == 1 and m.healthy for m in received):
        raise SystemExit(f"phase8 boot1 healthy not observed: count={len(received)}")

    seq = 4
    deadline = time.time() + 8.0
    while time.time() < deadline and not any(
        m.monitor_generation == 1 and (not m.healthy) and m.stop_new_dispatch and m.max_linear_mps <= 0.16
        for m in received
    ):
        seq += 2
        write_shm_page(seq, time.monotonic_ns(), runq_p99_us=15000)
        rclpy.spin_once(node, timeout_sec=0.05)
        time.sleep(0.05)
    if not any(
        m.monitor_generation == 1 and (not m.healthy) and m.stop_new_dispatch and m.max_linear_mps <= 0.16
        for m in received
    ):
        raise SystemExit("phase8 boot1 degradation not observed")
finally:
    stop_proc(p1, f1)

# 2) Second boot: persisted monitor_generation increments to 2.
received.clear()
p2, f2 = start_sysmon(gen_path, "sysmon_boot2.log")
try:
    deadline = time.time() + 8.0
    while time.time() < deadline and not any(m.monitor_generation == 2 for m in received):
        write_shm_page(20, time.monotonic_ns(), runq_p99_us=500)
        rclpy.spin_once(node, timeout_sec=0.05)
    if not any(m.monitor_generation == 2 for m in received):
        raise SystemExit(f"phase8 boot2 generation=2 not observed: gens={[m.monitor_generation for m in received]}")
finally:
    stop_proc(p2, f2)

# 3) Unwritable generation state path -> fail-closed (no /system_health/speed_cap published).
received.clear()
p3, f3 = start_sysmon("/nonexistent_sysmon_dir_p1_5/monitor.gen", "sysmon_failclosed.log")
try:
    end = time.time() + 1.2
    while time.time() < end:
        rclpy.spin_once(node, timeout_sec=0.05)
    if received:
        raise SystemExit(f"phase8 unwritable state path unexpectedly published {len(received)} msg(s)")
finally:
    stop_proc(p3, f3)

node.destroy_subscription(sub)
node.destroy_node()
rclpy.shutdown()
print("ok: system_monitor_node 320B shm + generation persistence + fail-closed passed")
PY

# 阶段 9：批处理跨进程 ROS_DOMAIN_ID 租约与 summary.json 严格身份对账单测（12/12）。
(cd "${ROOT_DIR}" && timeout 30 python3 -m unittest scripts/test_cluster_sim_batch.py -v)

echo "motion epoch and health latch check passed"