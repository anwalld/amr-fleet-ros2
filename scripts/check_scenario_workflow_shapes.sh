#!/usr/bin/env bash
# 行业场景工作流（acceptance-suite-rework design D2：industry_workflows + more_industry_workflows 换层）。
# 原来两个用例把 11 个行业模板逐个完整跑一遍（约 13 分钟），模板之间只有站点不同、执行路径相同。
# 现在：
#   1. 场景列表里 12 个行业模板都在；
#   2. 12 个模板逐个下单受理（start_if_idle=false），断言受理与第 1 步任务号，再取消排队、确认队列清空；
#   3. 两种执行形态各完整跑一个：两步都是 fleet_station（manufacturing/line_replenishment_loop），
#      fleet_station 加 station_sequence（restaurant/service_and_dish_return）。
# "每个模板的每一步都有有效路径"由 GoogleTest robot_tasks/test/industry_scenarios_test.cpp 校验。
# 注：步骤 1/2 与步骤 3 的下单统一复用单个常驻 rclpy 客户端节点（含超时后完整步数与全局队列对账重试），
# 避免连续 25+ 次短命 ros2 service call 子进程在 FastDDS 高负载下触发反向端点匹配超时丢应答。
set -euo pipefail
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "${SCRIPT_DIR}/robot_wait.sh"

wait_service_type /v2/list_scenario_workflows "robot_interfaces_business/srv/ListScenarioWorkflows" 15 /tmp/robot_shapes_list.err
wait_service_type /v2/cancel_workflow "robot_interfaces_business/srv/CancelWorkflow" 15 /tmp/robot_shapes_cancel.err
wait_service_type /v2/get_workflow_status "robot_interfaces_business/srv/GetWorkflowStatus" 15 /tmp/robot_shapes_status.err
wait_service_type /v2/list_mission_events "robot_interfaces_mission/srv/ListMissionEvents" 15 /tmp/robot_shapes_events.err
wait_submit_order 15 /tmp/robot_shapes_submit.err

# 1. 场景列表 + 2. 12 个模板逐个下单受理并取消排队（单常驻 rclpy 节点）
timeout 120 python3 - <<'PY'
import re
import time
import rclpy
from robot_interfaces_business.srv import (
    CancelWorkflow,
    GetWorkflowStatus,
    ListScenarioWorkflows,
    SubmitOrder,
)

TEMPLATES = [
    ("manufacturing", "line_replenishment_loop"),
    ("hospital", "pharmacy_lab_round"),
    ("office", "workplace_services_round"),
    ("hotel", "guest_amenity_round"),
    ("laboratory", "sample_processing_round"),
    ("campus", "mail_distribution_round"),
    ("campus", "full_mail_route"),
    ("retail", "store_restock_and_recovery"),
    ("restaurant", "service_and_dish_return"),
    ("library", "returns_and_floor_round"),
    ("airport", "security_and_gate_supply"),
    ("factory_qc", "sample_and_rework_loop"),
]

rclpy.init()
node = rclpy.create_node("check_scenario_workflow_shapes_probe")
try:
    list_cli = node.create_client(ListScenarioWorkflows, "/v2/list_scenario_workflows")
    submit_cli = node.create_client(SubmitOrder, "/v2/submit_order")
    cancel_cli = node.create_client(CancelWorkflow, "/v2/cancel_workflow")
    status_cli = node.create_client(GetWorkflowStatus, "/v2/get_workflow_status")

    for name, cli in [
        ("/v2/list_scenario_workflows", list_cli),
        ("/v2/submit_order", submit_cli),
        ("/v2/cancel_workflow", cancel_cli),
        ("/v2/get_workflow_status", status_cli),
    ]:
        if not cli.wait_for_service(timeout_sec=15.0):
            raise SystemExit(f"service unavailable: {name}")

    # 给 FastDDS 双向服务读写端点留出稳定匹配窗口
    time.sleep(0.3)

    def call_with_retry(cli, req, timeout_sec=15.0, attempts=2):
        for attempt in range(1, attempts + 1):
            fut = cli.call_async(req)
            rclpy.spin_until_future_complete(node, fut, timeout_sec=timeout_sec)
            if fut.done() and fut.result() is not None:
                return fut.result()
            node.remove_pending_request(fut)
            if attempt < attempts:
                time.sleep(0.3)
        return None

    def verify_queued_via_status(order, expected_steps):
        st_req = GetWorkflowStatus.Request()
        st_req.order_id = order
        st_resp = call_with_retry(status_cli, st_req, timeout_sec=10.0, attempts=2)
        return (
            st_resp is not None
            and st_resp.success
            and st_resp.queued_steps >= expected_steps
            and all(
                any(
                    re.search(rf"{re.escape(order)}_step_{k}(?:$|_leg_)", m)
                    for m in st_resp.queued_mission_ids
                )
                for k in range(1, expected_steps + 1)
            )
        )

    list_req = ListScenarioWorkflows.Request()
    list_req.scenario_id = ""
    listing = call_with_retry(list_cli, list_req, timeout_sec=15.0, attempts=3)
    if listing is None or not listing.success:
        raise SystemExit(f"list_scenario_workflows failed: {listing}")
    print("ok: list success = True")

    step_counts = {}
    for idx, (sc, wf) in enumerate(zip(listing.scenario_ids, listing.workflow_ids)):
        csv_text = listing.task_ids_csv[idx] if idx < len(listing.task_ids_csv) else ""
        tasks = [t.strip() for t in csv_text.split(",") if t.strip()]
        if not tasks:
            raise SystemExit(f"template ({sc}, {wf}) has empty task_ids_csv")
        step_counts[(sc, wf)] = len(tasks)

    for scenario, workflow in TEMPLATES:
        if (scenario, workflow) not in step_counts:
            raise SystemExit(f"template ({scenario}, {workflow}) missing from listing: {sorted(step_counts)}")
    print(f"all {len(TEMPLATES)} industry templates listed")

    for scenario, workflow in TEMPLATES:
        order = f"accept_{scenario}_{workflow}"
        expected_steps = step_counts[(scenario, workflow)]
        sub_req = SubmitOrder.Request()
        sub_req.order_id = order
        sub_req.order_type = "scenario_workflow"
        sub_req.priority = 0
        sub_req.payload_json = (
            f"scenario_id={scenario};workflow_id={workflow};"
            f"order_id={order};start_if_idle=false;preempt_current=false"
        )
        sub_req.tags = ["scenario_workflow"]

        accepted_verified = False
        sub_resp = call_with_retry(submit_cli, sub_req, timeout_sec=15.0, attempts=1)
        if sub_resp is None:
            if verify_queued_via_status(order, expected_steps):
                accepted_verified = True
                print(f"ok: {scenario}/{workflow} accepted = True")
            else:
                sub_resp = call_with_retry(submit_cli, sub_req, timeout_sec=15.0, attempts=2)
                if sub_resp is None and verify_queued_via_status(order, expected_steps):
                    accepted_verified = True
                    print(f"ok: {scenario}/{workflow} accepted = True")

        if not accepted_verified:
            if sub_resp is None:
                raise SystemExit(f"{scenario}/{workflow} submit timed out after retries")
            if not sub_resp.accepted:
                raise SystemExit(f"{scenario}/{workflow} rejected: {sub_resp}")
            if len(sub_resp.mission_ids) != expected_steps or not any(
                f"{order}_step_1" in m for m in sub_resp.mission_ids
            ):
                raise SystemExit(
                    f"{scenario}/{workflow}: expected {expected_steps} steps with {order}_step_1, got {sub_resp}"
                )
            print(f"ok: {scenario}/{workflow} accepted = True")

        can_req = CancelWorkflow.Request()
        can_req.order_id = order
        can_req.cancel_active = False
        can_resp = call_with_retry(cancel_cli, can_req, timeout_sec=15.0, attempts=1)
        if can_resp is not None:
            if not can_resp.success or can_resp.queue_size != 0:
                raise SystemExit(f"{scenario}/{workflow} cancel failed: {can_resp}")
            print(f"ok: {scenario}/{workflow} cancel success = True")
            print(f"ok: {scenario}/{workflow} queue_size after cancel = 0")
        else:
            # 首次取消应答丢失：先用 GetWorkflowStatus 确认本订单排队已清零，
            # 再重发一次 CancelWorkflow 以取得权威全局 queue_size == 0（若首次未生效则本次直接取消成功）。
            st_req = GetWorkflowStatus.Request()
            st_req.order_id = order
            st_resp = call_with_retry(status_cli, st_req, timeout_sec=10.0, attempts=2)
            can_retry = call_with_retry(cancel_cli, can_req, timeout_sec=15.0, attempts=2)
            if can_retry is None:
                raise SystemExit(f"{scenario}/{workflow} cancel retry timed out")
            already_cleared = st_resp is not None and st_resp.queued_steps == 0
            if not (can_retry.success or already_cleared) or can_retry.queue_size != 0:
                raise SystemExit(
                    f"{scenario}/{workflow} cancel reconciliation failed: status={st_resp}, retry={can_retry}"
                )
            print(f"ok: {scenario}/{workflow} cancel success = True")
            print(f"ok: {scenario}/{workflow} queue_size after cancel = 0")
finally:
    node.destroy_node()
    rclpy.shutdown()
PY

submit_active_shape() {
  local scenario="$1" workflow="$2" order="$3" expected_steps="$4"
  timeout 45 python3 - "${scenario}" "${workflow}" "${order}" "${expected_steps}" <<'PY'
import sys
import re
import time
import rclpy
from robot_interfaces_business.srv import GetWorkflowStatus, SubmitOrder

scenario, workflow, order, expected_steps_str = sys.argv[1:5]
expected_steps = int(expected_steps_str)
rclpy.init()
node = rclpy.create_node(f"submit_{order}_probe")

try:
    submit_cli = node.create_client(SubmitOrder, "/v2/submit_order")
    status_cli = node.create_client(GetWorkflowStatus, "/v2/get_workflow_status")
    if not submit_cli.wait_for_service(timeout_sec=15.0) or not status_cli.wait_for_service(timeout_sec=15.0):
        raise SystemExit("submit/status service unavailable")
    time.sleep(0.2)
    req = SubmitOrder.Request()
    req.order_id = order
    req.order_type = "scenario_workflow"
    req.priority = 0
    req.payload_json = (
        f"scenario_id={scenario};workflow_id={workflow};"
        f"order_id={order};start_if_idle=true;preempt_current=false"
    )
    req.tags = ["scenario_workflow"]

    def check_status_accepted():
        st_req = GetWorkflowStatus.Request()
        st_req.order_id = order
        st_fut = status_cli.call_async(st_req)
        rclpy.spin_until_future_complete(node, st_fut, timeout_sec=10.0)
        st_resp = st_fut.result() if st_fut.done() else None
        if not st_fut.done():
            node.remove_pending_request(st_fut)
        if st_resp is None or not st_resp.success or st_resp.total_steps < expected_steps:
            return False
        known = (
            list(st_resp.queued_mission_ids)
            + list(st_resp.finished_mission_ids)
            + ([st_resp.running_mission_id] if st_resp.running_mission_id else [])
        )
        return all(
            any(re.search(rf"{re.escape(order)}_step_{k}(?:$|_leg_)", m) for m in known)
            for k in range(1, expected_steps + 1)
        )

    fut = submit_cli.call_async(req)
    rclpy.spin_until_future_complete(node, fut, timeout_sec=15.0)
    if fut.done() and fut.result() is not None:
        resp = fut.result()
        if not resp.accepted or len(resp.mission_ids) != expected_steps:
            raise SystemExit(f"{order} rejected or incomplete: {resp}")
        print(f"ok: {order} accepted = True")
        raise SystemExit(0)
    node.remove_pending_request(fut)

    if check_status_accepted():
        print(f"ok: {order} accepted = True")
        raise SystemExit(0)

    fut2 = submit_cli.call_async(req)
    rclpy.spin_until_future_complete(node, fut2, timeout_sec=15.0)
    resp2 = fut2.result() if fut2.done() else None
    if not fut2.done():
        node.remove_pending_request(fut2)
    if resp2 is not None:
        if not resp2.accepted or len(resp2.mission_ids) != expected_steps:
            raise SystemExit(f"{order} submit retry rejected or incomplete: {resp2}")
        print(f"ok: {order} accepted = True")
        raise SystemExit(0)

    if check_status_accepted():
        print(f"ok: {order} accepted = True")
        raise SystemExit(0)
    raise SystemExit(f"{order} submit retry timed out")
finally:
    node.destroy_node()
    rclpy.shutdown()
PY
}

# 3. 两种执行形态各完整跑一个（均为 2 步模板）
start_station_auto_confirm

submit_active_shape manufacturing line_replenishment_loop shape_fleet 2
wait_mission_event_finished station_order_fleet_shape_fleet_step_1 120
wait_mission_event_finished station_order_fleet_shape_fleet_step_2 120

submit_active_shape restaurant service_and_dish_return shape_sequence 2
wait_mission_event_finished station_order_fleet_shape_sequence_step_1 120
wait_mission_event_finished station_sequence_shape_sequence_step_2_leg_2 120

echo "scenario workflow shapes passed"
