#!/usr/bin/env bash
# 多机路权压测（M2 起；M3 加死锁指标列）。
# 用法：scripts/run_fleet_traffic_stress.sh <车数> <分钟> <模式 rolling|whole_route> [输出目录]
# 环境变量（M3）：
#   NETWORK=workshop|workshop_2way|warehouse   路网（默认 workshop，M2 的数字在它上面）
#   DEADLOCK_RESOLUTION=true|false              死锁解除开关（默认 true；false 只检测不解除）
# 拉起 fleet_sim.launch.py（任务中枢 + 无 Nav2 的 navigate_sequence_server + N 个运动学代理，
# 不开 Gazebo），再运行 fleet_traffic_stress.py 随机下单、每秒记录、判定违规、采死锁指标。
# 结果：<输出目录>/{state.csv,tasks.csv,violations.csv,deadlocks.csv,summary.json,launch.log}
# CONSOLE_CAPTURE=1（M4，默认关闭）：仿真栈运行期间同时用 console_capture.py 录调度台回放，
#   写到 <输出目录>/console.jsonl（日志 console.capture.log）。采集失败不影响判定和退出码。
# 退出码：0 = 无违规，1 = 有违规，2 = 车队没就绪。
set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT_DIR="$(cd "${SCRIPT_DIR}/.." && pwd)"
NIGHTLY_LOCK_FILE="${HOME}/.robot-nightly.lock"
check_nightly_lock() {
  command -v flock >/dev/null 2>&1 || return 0
  if [[ "${ROBOT_NIGHTLY_LOCK_HELD:-0}" == "1" ]]; then
    if [[ ! "${ROBOT_NIGHTLY_LOCK_OWNER:-}" =~ ^[0-9]+$ ]] || ! kill -0 "${ROBOT_NIGHTLY_LOCK_OWNER}" 2>/dev/null; then
      echo "拒绝运行：ROBOT_NIGHTLY_LOCK_HELD=1 但 ROBOT_NIGHTLY_LOCK_OWNER 无效或进程未存活" >&2
      exit 1
    fi
    if flock -n "${NIGHTLY_LOCK_FILE}" true 2>/dev/null; then
      echo "拒绝运行：ROBOT_NIGHTLY_LOCK_HELD=1 但未检测到有效夜跑锁 ${NIGHTLY_LOCK_FILE}" >&2
      exit 1
    fi
    return 0
  fi
  if [[ -e "${NIGHTLY_LOCK_FILE}" ]] && ! flock -n "${NIGHTLY_LOCK_FILE}" true 2>/dev/null; then
    echo "拒绝运行：检测到正式夜跑正在持有锁 ${NIGHTLY_LOCK_FILE}" >&2
    exit 1
  fi
}
check_nightly_lock
ROBOTS="${1:?robots}"
MINUTES="${2:?minutes}"
MODE="${3:?mode}"
NETWORK="${NETWORK:-workshop}"
DEADLOCK_RESOLUTION="${DEADLOCK_RESOLUTION:-true}"
OUT_DIR="${4:-/tmp/fleet_stress_${ROBOTS}_${MODE}_${NETWORK}_$(date +%Y%m%d_%H%M%S)}"
mkdir -p "${OUT_DIR}"
echo "network=${NETWORK} deadlock_resolution=${DEADLOCK_RESOLUTION}" > "${OUT_DIR}/config.txt"

set +u
# shellcheck disable=SC1091  # 运行时才有的工作区环境
source "${ROOT_DIR}/install/setup.bash"
set -u
export ROS_DOMAIN_ID="${ROS_DOMAIN_ID:-$((RANDOM % 150 + 50))}"

# 追加写：关栈时本脚本也往这个日志写一行标记（见 stress_process_exits.py）。
: > "${OUT_DIR}/launch.log"
setsid ros2 launch robot_bringup fleet_sim.launch.py \
  fleet_size:="${ROBOTS}" network:="${NETWORK}" traffic_reservation_mode:="${MODE}" \
  traffic_deadlock_resolution_enabled:="${DEADLOCK_RESOLUTION}" \
  >>"${OUT_DIR}/launch.log" 2>&1 < /dev/null &
LAUNCH_PGID=$!
LAUNCH_REAPED=0

TILDE="~"  # 写进 meta.source 时把家目录缩写成 ~
CAPTURE_PID=""
if [[ "${CONSOLE_CAPTURE:-0}" == "1" ]]; then
  python3 "${SCRIPT_DIR}/console_capture.py" --out "${OUT_DIR}/console.jsonl" \
    --network "${NETWORK}" --robots "${ROBOTS}" --mode "${MODE}" \
    --source "${OUT_DIR/#${HOME}/${TILDE}}" \
    > "${OUT_DIR}/console.capture.log" 2>&1 < /dev/null &
  CAPTURE_PID=$!
fi

# 先停采集（INT 后最多等 5 秒），再停仿真栈。
# shellcheck disable=SC2329  # 由 cleanup 调用
stop_capture() {
  [[ -n "${CAPTURE_PID}" ]] || return 0
  kill -INT "${CAPTURE_PID}" 2>/dev/null
  for _ in 1 2 3 4 5 6 7 8 9 10; do
    kill -0 "${CAPTURE_PID}" 2>/dev/null || break
    sleep 0.5
  done
  kill -KILL "${CAPTURE_PID}" 2>/dev/null
  CAPTURE_PID=""
}
# launch 是本脚本的直接子进程，先判定它是否已经退出，再标记主动关栈。
launch_exited_early() {
  if kill -0 "${LAUNCH_PGID}" 2>/dev/null; then
    return 1
  fi
  local launch_rc=0
  wait "${LAUNCH_PGID}" || launch_rc=$?
  LAUNCH_REAPED=1
  echo "[stress] ros2 launch exited before shutdown rc=${launch_rc}" >> "${OUT_DIR}/launch.log"
  return 0
}

# shellcheck disable=SC2329  # 由 trap 调用
cleanup() {
  local rc=$?
  local launch_rc=0
  local step
  stop_capture
  if launch_exited_early && (( rc == 0 )); then
    rc=1
  fi
  echo "[stress] stopping stack" >> "${OUT_DIR}/launch.log"
  # launch 首进程退出后，同一进程组中仍可能有节点存活。
  if kill -0 -- "-${LAUNCH_PGID}" 2>/dev/null; then
    kill -INT -- "-${LAUNCH_PGID}" 2>/dev/null
    for ((step=0; step<20; step++)); do
      kill -0 -- "-${LAUNCH_PGID}" 2>/dev/null || break
      sleep 0.5
    done
    if kill -0 -- "-${LAUNCH_PGID}" 2>/dev/null &&
        kill -KILL -- "-${LAUNCH_PGID}" 2>/dev/null; then
      echo "[stress] ros2 launch group killed after SIGINT timeout" >> "${OUT_DIR}/launch.log"
      if (( rc == 0 )); then
        rc=1
      fi
    fi
  fi
  if (( ! LAUNCH_REAPED )); then
    wait "${LAUNCH_PGID}" || launch_rc=$?
    LAUNCH_REAPED=1
    echo "[stress] ros2 launch shutdown rc=${launch_rc}" >> "${OUT_DIR}/launch.log"
  fi
  if (( launch_rc == 137 )); then
    echo "[stress] ros2 launch killed rc=${launch_rc}" >> "${OUT_DIR}/launch.log"
    if (( rc == 0 )); then
      rc=1
    fi
  fi
  echo "fleet traffic stress (${ROBOTS} robots, ${MINUTES} min, ${MODE}, ${NETWORK}) rc=${rc} -> ${OUT_DIR}"
  exit "${rc}"
}
trap cleanup EXIT

# 等任务中枢的服务就绪（ros2 CLI 带超时，DDS 卡住时不会挂死）。
deadline=$((SECONDS + 90))
until timeout 15 ros2 service type /v2/submit_order >/dev/null 2>&1 && \
      timeout 15 ros2 service type /v2/request_route_segment >/dev/null 2>&1; do
  if ! kill -0 "${LAUNCH_PGID}" 2>/dev/null || (( SECONDS >= deadline )); then
    echo "mission runner did not start" >&2
    exit 2
  fi
  sleep 2
done

python3 "${SCRIPT_DIR}/fleet_traffic_stress.py" \
  --robots "${ROBOTS}" --minutes "${MINUTES}" --mode "${MODE}" --out "${OUT_DIR}" \
  --network "${NETWORK}" --deadlock-resolution "${DEADLOCK_RESOLUTION}" \
  2>&1 | tee "${OUT_DIR}/stress.log"
rc=${PIPESTATUS[0]}
uptime >>"${OUT_DIR}/stress.log"
exit "${rc}"
