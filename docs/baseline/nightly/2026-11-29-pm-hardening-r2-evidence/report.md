# 夜跑报告 2026-11-29

- 被测代码：`5136aaf-b17887e-post-merge-r2`
- 开始：2026-11-29 14:01:56；报告生成：2026-11-29 18:56:53
- 主机：lm-worker-1，4 核；负载 0.62 0.39 0.31
- 输出目录（CSV、日志留在虚拟机）：`/home/ubuntu/nightly/2026-11-29-pm-hardening-20261129-r2`

| 阶段 | 结论 | 用时 | 摘要 |
| --- | --- | --- | --- |
| 1 编译 | PASS | 287s | colcon build rc=0；Summary: 21 packages finished [4min 47s] |
| 2 单测 | PASS | 21s | colcon test rc=0，test-result rc=0，total=731；Summary: 731 tests, 0 errors, 0 failures, 0 skipped |
| 3 全量验收 | PASS | 4862s | 阶段 3 使用固定参考 rework6-r2，摘要与覆盖见 reference.log。 |
| 4 一键演示 | PASS | 245s | 用时 235s；关键日志缺 0/4 条；动作失败 0 次 |
| 5 交通压测矩阵 | PASS | 10844s | 6 组中 0 组退出码非 0（1 = 有安全违规，2 = 车队没就绪），0 组没有完成任务，0 组有进程中途退出或无法检查，0 组停摆或无法检查；路网 workshop_2way，每组 30 分钟 |
| 6 死锁场景 | PASS | 694s | 调度台回放录像： |
| 7 调度台冒烟 | PASS | 690s | 冒烟脚本 rc=0，通信边界见 console_service_boundary.tsv |

## 阶段 1 编译（PASS）

colcon build rc=0；Summary: 21 packages finished [4min 47s]

## 阶段 2 单测（PASS）

colcon test rc=0，test-result rc=0，total=731；Summary: 731 tests, 0 errors, 0 failures, 0 skipped

## 阶段 3 全量验收（PASS）

阶段 3 使用固定参考 rework6-r2，摘要与覆盖见 reference.log。
通过 110/110（判定：用例完整且全部 PASS 才算通过）
对比 /home/ubuntu/robot-dagu-workspaces/pm-hardening-20261129-r2/workspace/docs/baseline/acceptance_baseline.tsv：新失败 0，新通过 0，状态变化 0 项，新增 0 项，已删除 0 项（对比只作报告，不参与判定）

超预算（只提醒）：

| 用例 | 耗时 s | 预算 s |
| --- | --- | --- |
| `ops:site_config_activation` | 13 | 10 |
阶段 3 逐项对照见 reference_compare.tsv。

## 阶段 4 一键演示（PASS）

用时 235s；关键日志缺 0/4 条；动作失败 0 次

## 阶段 5 交通压测矩阵（PASS）

6 组中 0 组退出码非 0（1 = 有安全违规，2 = 车队没就绪），0 组没有完成任务，0 组有进程中途退出或无法检查，0 组停摆或无法检查；路网 workshop_2way，每组 30 分钟

每车单数与最长静止（只对 rolling 判停摆）：
- 2台whole_route：robot_1 11 单/静止 89s、robot_2 8 单/静止 512s；全队最长静止 5s
- 2台rolling：robot_1 19 单/静止 77s、robot_2 23 单/静止 58s；全队最长静止 5s
- 4台whole_route：robot_1 7 单/静止 370s、robot_2 5 单/静止 631s、robot_3 6 单/静止 252s、robot_4 2 单/静止 1032s；全队最长静止 6s
- 4台rolling：robot_1 15 单/静止 52s、robot_2 17 单/静止 46s、robot_3 17 单/静止 24s、robot_4 16 单/静止 48s；全队最长静止 4s
- 6台whole_route：robot_1 5 单/静止 535s、robot_2 1 单/静止 1206s、robot_3 3 单/静止 570s、robot_4 1 单/静止 1575s、robot_5 3 单/静止 506s、robot_6 3 单/静止 1261s；全队最长静止 506s
- 6台rolling：robot_1 9 单/静止 44s、robot_2 11 单/静止 36s、robot_3 11 单/静止 35s、robot_4 11 单/静止 36s、robot_5 10 单/静止 43s、robot_6 8 单/静止 36s；全队最长静止 2s

调度台回放录像：
- stress_6_rolling/console.jsonl：87500 行，26M

| robots | mode | network | rc | tasks | throughput_per_h | mean_wait_route_s | violations | deadlocks | reroute | backoff | pause | resolve_ms_mean | resolve_ms_max | detect_us_mean | detect_us_max |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| 2 | whole_route | workshop_2way | 0 | 19 | 38.0 | 73.25 | 0 | 3 | 0 | 3 | 0 | 463.8 | 930.4 | 34.0 | 228.6 |
| 2 | rolling | workshop_2way | 0 | 42 | 84.0 | 3.53 | 0 | 3 | 1 | 2 | 0 | 492.7 | 976.8 | 6.6 | 166.2 |
| 4 | whole_route | workshop_2way | 0 | 20 | 40.0 | 175.76 | 0 | 9 | 3 | 6 | 0 | 420.6 | 743.7 | 60.1 | 221.2 |
| 4 | rolling | workshop_2way | 0 | 65 | 130.0 | 17.62 | 0 | 13 | 7 | 6 | 0 | 449.1 | 995.8 | 11.9 | 88.4 |
| 6 | whole_route | workshop_2way | 0 | 16 | 32.0 | 226.8 | 0 | 14 | 2 | 11 | 1 | 669.4 | 5901.5 | 79.9 | 1137.9 |
| 6 | rolling | workshop_2way | 0 | 60 | 120.0 | 92.06 | 0 | 14 | 5 | 9 | 0 | 401.6 | 905.0 | 28.3 | 320.6 |
阶段 5 六组指标、样本可比性及差值见 reference_compare.tsv。

## 阶段 6 死锁场景（PASS）

调度台回放录像：
- scenario_head_on_1.console.jsonl：780 行，244K
- scenario_head_on_2.console.jsonl：735 行，232K
- scenario_head_on_3.console.jsonl：735 行，232K
- scenario_outside_wait_1.console.jsonl：1099 行，316K
- scenario_outside_wait_2.console.jsonl：1098 行，316K
- scenario_outside_wait_3.console.jsonl：1181 行，332K
- scenario_ring3_1.console.jsonl：3089 行，916K
- scenario_ring3_2.console.jsonl：3103 行，920K
- scenario_ring3_3.console.jsonl：3114 行，920K
场景脚本 rc=0；PASS 9/9 遍

| scenario | round | detected | action | yield_robot | resolution_ms | detect_s | tasks_done | violations | verdict | note |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| head_on | 1 | yes | reroute | robot_1 | 337 | 3.8 | 2/2 | 0 | PASS | - |
| head_on | 2 | yes | reroute | robot_1 | 779 | 3.9 | 2/2 | 0 | PASS | - |
| head_on | 3 | yes | reroute | robot_1 | 320 | 3.6 | 2/2 | 0 | PASS | - |
| ring3 | 1 | yes | backoff | robot_2 | 863 | 3.8 | 3/3 | 0 | PASS | - |
| ring3 | 2 | yes | backoff | robot_2 | 489 | 4.0 | 3/3 | 0 | PASS | - |
| ring3 | 3 | yes | backoff | robot_2 | 534 | 4.1 | 3/3 | 0 | PASS | - |
| outside_wait | 1 | yes | reroute | robot_1 | 52 | 3.6 | 3/3 | 0 | PASS | - |
| outside_wait | 2 | yes | reroute | robot_1 | 313 | 3.7 | 3/3 | 0 | PASS | - |
| outside_wait | 3 | yes | reroute | robot_1 | 219 | 3.7 | 3/3 | 0 | PASS | - |
阶段 6 九项场景对照见 reference_compare.tsv。

## 阶段 7 调度台冒烟（PASS）

冒烟脚本 rc=0，通信边界见 console_service_boundary.tsv
```
metric	value
duration_s	300.3
snapshots	301
snapshot_hz	1.00
traffic_msgs	301
traffic_hz	1.00
events	10
event_hz	0.033
robots	6
robots_with_pose	6
pose_updates	13954
pose_hz_min	7.70
pose_hz.robot_1	7.72
pose_hz.robot_2	7.70
pose_hz.robot_3	7.81
pose_hz.robot_4	7.71
pose_hz.robot_5	7.75
pose_hz.robot_6	7.79
service_timeouts	0
latency_samples	13953
latency_p50_ms	18.47
latency_p95_ms	32.50
latency_max_ms	44.49
latency_skipped	0
frames	8155
fps	27.16
paint_p95_ms	1.956
console_rc	0
network	workshop_2way
qt_platform	offscreen
service_boundary	console_service_boundary.tsv
replay_check	OK event=10，graph=1，meta=1，pose=13955，snapshot=301，traffic=301；时长 301.3s；回放通过
verdict	PASS
```
阶段 7 冒烟对照见 smoke_reference_compare.tsv。
Ops 场景运行器 rc=0，原始结果为 console_ops_results.tsv
Ops 专项证据通过 10/10。
- `ops-ui:workflow_submit` PASS，目标 `ops_workflow_653bfbfb13d04d829c76975b6eaebf9c`。原始证据 `ops-evidence/workflow_submit/`。
- `ops-ui:workflow_control` PASS，目标 `ops_workflow_60f0e7b0f171413887dc2c35d8c62c2d`。原始证据 `ops-evidence/workflow_control/`。
- `ops-ui:fleet_submit_remote` PASS，目标 `ops_transport_54b2d2c1dd6940248bcd095a9869e3c0`。原始证据 `ops-evidence/fleet_submit_remote/`。
- `ops-ui:fleet_submit_local` PASS，目标 `ops_transport_3df45988205644118113977b844289c1`。原始证据 `ops-evidence/fleet_submit_local/`。
- `ops-ui:route_block` PASS，目标 `route_edge:receiving__storage_a`。原始证据 `ops-evidence/route_block/`。
- `ops-ui:fleet_enabled` PASS，目标 `robot_2`。原始证据 `ops-evidence/fleet_enabled/`。
- `ops-ui:clear_match` PASS，目标 `route_edge:receiving__storage_a`。原始证据 `ops-evidence/clear_match/`。
- `ops-ui:clear_owner_conflict` PASS，目标 `route_edge:receiving__storage_a`。原始证据 `ops-evidence/clear_owner_conflict/`。
- `ops-ui:clear_scope_conflict` PASS，目标 `route_edge:receiving__storage_a`。原始证据 `ops-evidence/clear_scope_conflict/`。
- `ops-ui:submit_timeout` PASS，目标 `ops_transport_7d3d95c88974402b8b0b8821eb0d8ced`。原始证据 `ops-evidence/submit_timeout/`。
通过 10/10（判定：用例完整且全部 PASS 才算通过）
对比 /home/ubuntu/robot-dagu-workspaces/pm-hardening-20261129-r2/workspace/docs/baseline/m4_ops_results.tsv：新失败 0，新通过 0，状态变化 0 项，新增 0 项，已删除 0 项（对比只作报告，不参与判定）

Ops 专项证据 rc=0，详情见 ops_evidence.json
Alarm 运行器 rc=0，证据 rc=0，详情见 alarm_evidence.json 和 alarm-evidence/
case	result
alarm_events_and_recovery	PASS
alarm_sim_stop	PASS
alarm_installation	PASS
任务控制重启检查 rc=0，详情见 task-control-restart/results.tsv
case	status
d16	PASS
fleet	PASS
dispatcher-state	PASS
d16-state	PASS
任务控制仿真 rc=0，详情见 task-control-scenarios/results.tsv
case	status
d16-delayed-reply	PASS
d16-route-hazard	PASS
d16-motion-cutover	PASS
fleet-rolling	PASS
fleet-whole-route	PASS
fleet-cancel-paused	PASS
fleet-restart-held	PASS
fleet-restart-missing-route	PASS
fleet-restart-paused-rolling	PASS
fleet-restart-paused-whole-route	PASS

## 提示：不带 timeout 的 ros2 service call

FastDDS 高负载下会丢服务应答，不带超时的调用会挂到 600 秒上限。
按行粗查（同一行没有 `timeout`）：0 个脚本共 0 处，其中共用助手 `scripts/robot_wait.sh` 0 处；明细 `/home/ubuntu/nightly/2026-11-29-pm-hardening-20261129-r2/untimed_service_calls.txt`。
