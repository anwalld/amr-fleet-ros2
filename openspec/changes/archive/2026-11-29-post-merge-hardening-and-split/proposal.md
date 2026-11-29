# Proposal

四方合流后稳定性尾项加固（6 项 P1 + 3 项压测基建盲区）与 `mission_runner_node.cpp` 瘦身分文件。

## Why

PR #13（`5136aaf`）已完成四方合流、U19 环外上游剥离与静态审计主线修复并通过 8/8 正式共同夜跑，但文档中仍有两类明确记录的未闭环工程债：

1. **稳定性与观测尾项**：静态审计复核文档（`docs/handoffs/changes/project-static-audit-2026-11-27-review.md`）登记了 6 项“合流后再修”的属实 P1 缺陷（`P1-01`、`P1-02`、`P1-03`、`P1-04`、`P1-07`、`P1-10`），且 458s 静默停摆根因报告（`docs/handoffs/defects/v4-rolling-retest-458s-stall-diagnosis.md`）暴露了压测脚本 3 处观测与锁门禁盲区。
2. **超大单文件可维护性债**：`src/robot_tasks/src/mission_runner_node.cpp` 已膨胀至 7,198 行（193 个成员函数），将任务队列、车队远程控制、站点订单估时、设施场景与重启恢复全部揉在单个编译单元内，后续定位与迭代成本高。

## What Changes

本变更将两类收尾工作合并在一次独立分支与单轮正式共同夜跑中闭环，零 `.srv`/`.msg` 接口改动、零对外行为契约变更：

1. **6 项 P1 稳定性加固**：
   - `P1-01`：`mission_runner_node` 服务入口统一快照回滚，收口六类活跃取消/抢占入口与忙时回桩的单次原子提交；空闲直接回桩在发 goal 前显式落盘，失败仅保留安全 hold/generation。
   - `P1-02`：`parked_task_checkpoint.hpp` 写入路径补 `O_NOFOLLOW` + `fsync(fd)` + `rename` + `fsync(dir_fd)` 掉电原子落盘，并修复 `SyncDirectory()` 空父目录回退 `"."`。
   - `P1-03`：`agent_lease.hpp` 的 `AcceptRequestResponse` 改 copy-and-swap 强异常安全（保留跨纪元 `pending_releases_` 核销契约）。
   - `P1-04`：`task_stop_observation.hpp` 的 `Observe(now, x, y, yaw = 0.0)` 补 `std::isfinite` 与航向角漂移门限及单测，并在车队代理现有调用处接入 `pose_.yaw`。车队代理的改动限于这一处参数接线和 P1-07。
   - `P1-07`：`fleet_robot_agent_node.cpp` 的 `FlushPendingWrites` 修复 20Hz 重发活锁（增加重试退避，零接口改动）。
   - `P1-10`：`mission_runner_node` 重启恢复 `remote_tasks_` 时同步推进 `next_fleet_task_sequence_` 与 `next_queue_sequence_`。
2. **3 项压测基建盲区修复**：
   - `scripts/run_fleet_traffic_stress.sh` 补 `~/.robot-nightly.lock` 双判据锁门禁，并修复 `cleanup()` 重复 wait、SIGINT 超时强杀误判与 launch 首进程退出后同组成员残留。
   - `scripts/stress_process_exits.py` 补关栈回执检查，防止 `ros2 launch` 遭 `SIGKILL` 漏检。
   - `scripts/fleet_traffic_stress.py` 补 `/traffic/state` 与 `/<robot>/odom` 消息新鲜度检查，防止节点死后静默复写缓存以 `rc=0` 退出。
3. **`mission_runner_node.cpp` 纯结构瘦身分文件**：
   - 提取内部私有头 `src/robot_tasks/src/mission_runner_node.hpp`，按领域将 193 个成员函数拆分为 5 个 `.cpp` 编译单元，同步更新 `src/robot_tasks/CMakeLists.txt`。

## Capabilities

本变更标记 `skip_specs: true`：仅做内部可靠性加固、测试基建观测补齐与 C++ 编译单元拆分，不新增或修改任何 ROS 接口或 OpenSpec 对外规格行为。

## Impact

- 涉及包：`robot_tasks`、`robot_simulation` 及 `scripts/` 压测工具链。
- 验收要求：VM 隔离编译、全量单测（含新增回归单测）、静态门禁、以及基于最新主线冻结快照的完整 8/8 正式共同夜跑（核对 `source.manifest` 与零问题 `postcheck.json`）。
