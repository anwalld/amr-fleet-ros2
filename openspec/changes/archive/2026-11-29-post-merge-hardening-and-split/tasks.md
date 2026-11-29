# Tasks

## 1. 6 项 P1 稳定性加固

- [x] 1.1 收口 `P1-01` 公共三态原子提交原语，接入 `CancelQueuedMission`、`CancelWorkflow`、`CancelStationOrderBatch`、`AdmitQueuedMissions` 抢占、忙时 `RequestDockReturn` 与 `CancelMission`，保证候选至多一次同步写盘、失败仅保留安全 hold/generation、成功后才下发副作用；实现持久化失败时 hold/generation 的回滚契约：`PersistRestartState()` 仅在新置 hold 时自增，活跃取消失败时完整保留该安全转换并回滚业务字段，候选先置 hold 和入口已 held 时均不重复自增。
- [x] 1.2 修复 `P1-01` 空闲未 held 直接回桩：先检查 action server 并构造 goal，完整候选落盘成功后走 send-only 路径；失败恢复 profile/队列/暂停/取消/handle/active transport 等字段且不发 goal。
- [x] 1.3 实现 `P1-10`（按检查点中的 `remote_tasks_` 和保留队列记录推进 `next_fleet_task_sequence_` 与 `next_queue_sequence_`），补充回归单测。
- [x] 1.4 实现 `P1-02`（`parked_task_checkpoint.hpp` `O_NOFOLLOW` + `fsync(fd)` + `rename` + `fsync(dir_fd)`，并修复 `SyncDirectory()` 空父目录回退 `"."`，在既有测试中以friend 测试访问缝直接构造空父路径验证相对路径；R5B 为该测试补局部 RAII CWD 守卫与不抛出恢复）、`P1-03`（`agent_lease.hpp` copy-and-swap）、`P1-04`（`task_stop_observation.hpp` 非有限值与航向漂移门限与生产单处 `pose_.yaw` 接线）及 `P1-07`（`fleet_robot_agent_node.cpp` `FlushPendingWrites` 失败退避防 20Hz 活锁），补充对应单测。

## 2. 压测基建 3 处观测与锁门禁修复

- [x] 2.1 修复 `scripts/run_fleet_traffic_stress.sh` 双判据锁门禁、`cleanup()` 重复 wait 与 SIGINT 超时强杀误判并保持 `[stress] ros2 launch killed rc=` 日志契约，修复 `scripts/stress_process_exits.py` 关栈回执缺失检测、`scripts/fleet_traffic_stress.py` 话题新鲜度超时检测，并在 `scripts/test_static_audit_fixes.py` 覆盖 cleanup 的提前退出、SIGINT 自退、超时强杀，以及首进程退出后同组残留的反例；保留 `killed rc=` 真实退出码日志契约。

## 3. `mission_runner_node.cpp` 瘦身分文件

- [x] 3.1 提取内部私有头 `src/robot_tasks/src/mission_runner_node.hpp`，按领域拆分为 5 个 `.cpp` 编译单元并更新 `src/robot_tasks/CMakeLists.txt`，确保单文件体量显著下降且零对外接口/行为变化。

## 4. 验证与正式共同夜跑验收

- [x] 4.1 完成本地静态门禁（全部 5 个 `lint_*.py`、逐份 `bash -n`、`py_compile`、`openspec validate --strict`、`robot_guard.py verify-change`）、VM 隔离域 `colcon build` 与全量 `colcon test`、`cancel-atomic` 七入口失败/成功配对断言（按 ID 取消队列项与取消已暂停活跃任务分组，保持 planner 语义）、inotify ≤1、源码唯一显式提交点及隐式调用全部缓存命中复审、直接回桩异步 UUID 窗口隔离、终态 Planner 拒绝不可达防御分支源码复审、stress cleanup 三路径及同组残留的离线与隔离进程反例，`SyncDirectory()` friend 测试访问缝空父路径回归及负向对照、`rollback` 回桩错误文本同步，以及 `neon-check` 独立审计。R5B 仅施工 `mission_runner_restart.cpp`、`parked_task_checkpoint_test.cpp`、`scripts/check_mission_restart_reconciliation.py`；Codex 写完必须执行 Mac 静态/语法/离线单测自验并记录 `verification_runs`，Qoder 随后独立复验，Codex 自验不替代 VM/ROS 或独立审查。
- [x] 4.2 纳入基于最新主线的冻结快照并通过正式共同夜跑验收（核对 `source.manifest` 与零问题 `postcheck.json`）。
