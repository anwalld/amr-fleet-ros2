# Design

本设计针对 `main@5136aaf258aa347b05ef2c3d535133dd01b27092`，在首轮实现与独立审计基础上，先收口 `P1-01` 原子持久化闭环和两项次要稳健项，再保留原有 6 项 P1、3 项压测基建修复与纯机械编译单元拆分。全部改动严格留在既有 22 条白名单内，零 `.srv`/`.msg` 接口改动、零 `mission-v1` 快照格式变更，保持单线程执行器。

## D1. 6 项 P1 稳定性加固精确设计

1. **`P1-01`（`mission_runner_node` 持久化一致性与单次原子提交）**
   - 首轮已覆盖的直接队列/工作流写入、共享入队、暂停及车队远控入口继续保留原有回滚与故障保护；本次返工重点收口“队列先提交、活跃取消后提交”和“直接回桩未落盘即发 goal”两类审计缺口。
   - 在 `mission_runner_node.hpp/cpp` 与 `mission_runner_restart.cpp` 声明统一原语：`RequestActiveMissionCancel` 拆为“状态候选提交”和“无落盘副作用下发”，提交结果至少区分 `committed`、`rejected`、`persistence_failed`。公共 helper 接收候选队列、序号目标、队列启动标志和是否取消活跃任务，在同一快照中提交本次触及的持久化字段。
   - 普通导航候选保留 `active_station_transport_id_`、`current_goal_handle_` 与 `mission_active_`，只提交暂停清零、安全 hold/generation 和队列变化；`cancellation_requested_` 属于易失取消意图，不加入 `MissionRestartSnapshot`。站点运输无载荷终态与 `NEEDS_OPERATOR` 分支分别构造最终持久投影，后者允许持久化编码不变时零写盘。
   - 不变量：候选必须先达到最终持久投影；至多调用一次 `PersistRestartState()`；失败回滚本次业务字段，仅保留 `dispatch_held_=true`，新置 hold 时同时保留对应 `dispatch_hold_generation_` 自增。候选已建立 hold 时，保存失败不再递增；候选尚未建立时，由 `PersistRestartState()` 一次建立 hold 并自增。活跃取消回滚仅还原业务字段，删除将 generation 写回入口快照的赋值，保留实际发生的安全状态转换；入口已 held 时保存失败保持原 generation。成功后才释放资源、删除 execution、发布成功状态、发 cancel 或启动 goal。提交后的 `SetState → PublishState → PersistRestartState` 必须命中 `last_saved_` 缓存，否则视为设计失败。
   - 站点运输 Planner 拒绝时整体拒绝：不提交队列、序号或队列标志，不修改 transport、不释放资源、不发 cancel；仅保存已有安全 hold/generation，随后发布 `ERROR`。六个入口统一返回失败，Workflow/Batch 清空取消 ID 与 active 标志，队列大小保持原值。planner 的无载荷/有载荷分支和 `SubmitStationOrderBatch` 的逐项部分成功契约不变。
   - 七个写入口逐一接线：
     1. `CancelQueuedMission`：候选队列与可选活跃取消一次提交；失败不释放、不发 cancel。
     2. `CancelWorkflow`：同上；失败不写 `canceled_mission_ids`、不置 `active_cancel_requested`。
     3. `CancelStationOrderBatch`：同上；持久化成功前不生效任何批量取消结果。
     4. `AdmitQueuedMissions` / `ApplyQueuedMissionStartPolicy`：先计算 behavior-tree 决策，再把入队、序号、启动标志与抢占取消合并为一次候选；失败时序号和标志保持原值。
     5. `RequestDockReturn` 忙时回桩：dock 入队、序号、队列标志和活跃取消合并一次提交；失败时回桩任务不入队、不发抢占。
     6. `CancelMission`：裸活跃取消通过同一三态原语提交；失败返回持久化错误且不发任何取消。
     7. `RequestDockReturn` 空闲未 held 直接回桩：先检查 action server 并在局部构造 goal；候选设置 dock profile/file、清队列标志、临时 `checkpoint_dispatch_id_`、清 pause/cancel/handle/active station ID，并置 `mission_active_=true`。一次保存成功后立即清临时 checkpoint ID，走 send-only 路径，不再次 wait/reset；失败恢复全部提交前字段，仅保留安全 hold/generation，且不发 goal。保存成功并清临时 ID 后至 `SendMissionGoal` 的 `SetState("STARTING")` 之间，不得修改任何参与快照编码的字段（尤其 `managed_pause_revision_`），确保该状态发布命中 `last_saved_` 缓存。
   - 重启语义：`restart_recovery_required_` 与 `dispatch_held_` 继续冻结自动派发；仅对仍可见的 ACCEPTED/EXECUTING goal 尽力暂停并人工对账，不承诺取消旧 goal，也不承诺 pause 服务不可用时物理停住。goal accepted 后写回新 UUID 是独立异步窗口，不得宣称本返工已消除。
2. **`P1-02`（`parked_task_checkpoint.hpp` 掉电原子落盘）**
   - 锚点：`ParkedTaskCheckpointStore::Save`（`L83-L119`）与 `Invalidate`（`L180-L187`）。
   - 设计：`Save` 改用 POSIX `open(draft, O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600)` 写入完整序列化文本，执行 `fsync(fd)` + `close(fd)` 后再 `std::filesystem::rename(draft, checkpoint_)`，最后 `fsync` 父目录 `dir_fd`；`Invalidate` 删除后同样 `fsync` 父目录。父目录同步失败按持久化未确认返回失败，调用方沿用已有拒绝运动或继续保持停稳的路径。重命名/删除已生效时不得假设旧文件仍在。不引入 tombstone（延续复核决议）。
   - `SyncDirectory()` 对空 `parent_path()` 使用 `"."` 作为目录同步路径，避免相对 checkpoint 文件误报 `ENOENT`；仅在既有 `parked_task_checkpoint.hpp` 声明 friend 测试访问结构，并在 `parked_task_checkpoint_test.cpp` 中通过该结构把私有 `checkpoint_` 设为纯文件名后调用 `SyncDirectory()`。测试在临时目录 `chdir` 后验证成功，形成旧实现失败、新实现成功的直接回归；不新增测试文件或生产故障钩子。
3. **`P1-03`（`agent_lease.hpp` copy-and-swap）**
   - 锚点：`AgentLeaseTracker::AcceptRequestResponse`（`L53-L84`）。
   - 设计：在函数内基于临时副本（`next_active_epoch`、`next_retired`、`next_max_rev`、`next_held`、`next_held_leases`）完成全部校验与更新，全部通过后再一次性 `std::swap` 提交；校验失败时对象状态保持调用前原样。严禁清空跨纪元 `pending_releases_`（保持 `agent_lease_test.cpp` 既有契约）。
4. **`P1-04`（`task_stop_observation.hpp` 非有限值与航向漂移门限）**
   - 锚点：`TaskStopObservation::Observe`（`L12-L20`）及调用处 `fleet_robot_agent_node.cpp:L791`。
   - 设计：签名扩展为 `bool Observe(double now, double x, double y, double yaw = 0.0)`（默认参数保持旧单测源码兼容）。若 `!std::isfinite(now) || !std::isfinite(x) || !std::isfinite(y) || !std::isfinite(yaw)`，立即 `Reset()` 并返回 `false`；将航向角差（归一化至 `[-pi, pi]`）绝对值超过 `0.02 rad` 同样视为未停稳并重置窗口。`fleet_robot_agent_node.cpp` 调用处传入 `pose_.yaw`，补充单测覆盖 `NaN`/`Inf` 与原地旋转。经用户确认，代理节点仅为 P1-04 增加这一处参数接线，另修 P1-07，文件不拆分。
5. **`P1-07`（`fleet_robot_agent_node.cpp` 修复 20Hz 重发活锁）**
   - 锚点：`FleetTaskAgent::FlushPendingWrites`（`L1650-L1694`）。
   - 设计：车队状态失败会从回调立即重发，远程任务失败在 Tick 重试。对两条写入各设独立的 0.5 秒拒绝退避，以单调时间计时，保留最新车队状态和远程任务 FIFO 队首；成功且有待发项立即推进。沿用 RetryingRequest 的在途超时重发，独立用 `agent_request_test.cpp` 验证业务拒绝退避。零 `.srv` 接口改动。
6. **`P1-10`（`mission_runner_node` 重启恢复序列号推进）**
   - 锚点：构造函数读检查点（`L275-L280`）、`ReportRestartState`（`L6773`）、编号分配（`L1110`、`L2163`）。
   - 设计：从同一份已通过 robot_id 校验的检查点读取远端任务和保留的队列记录，推进两个分配计数器至最大有效序号之后。严格匹配完整数字后缀，处理最大整数溢出并禁止复用已占用编号；旧队列仍用于查询和对账，保持派发保护。

## D2. 3 项压测基建观测与锁门禁修复

1. **`scripts/run_fleet_traffic_stress.sh`**
   - 接入与 `scripts/run_acceptance_baseline.sh` 一致的 `~/.robot-nightly.lock` 双判据锁门禁（`ROBOT_NIGHTLY_LOCK_HELD` + `ROBOT_NIGHTLY_LOCK_OWNER`），避免在正式夜跑持锁期间被外部独立调用触发并发冲突，同时兼容夜跑阶段 5 和阶段 7 冒烟继承持锁环境。
   - 修正 `cleanup()` 重复 `wait`：以 `LAUNCH_REAPED` 记录 launch 首进程是否已回收，确保只 wait 一次并保留真实退出码。关栈独立检测本次 `setsid` 创建的进程组，即使首进程已回收也清理同组残留。组存在时先发 `SIGINT`，按 0.5 秒步进最多等 10 秒，仍存在才发 `SIGKILL`；确认发出强杀时记录诊断并返回非零，保留已有非零返回码。首进程真实退出码为 137 时继续输出 `[stress] ros2 launch killed rc=${launch_rc}`，其余组强杀只记录自己的诊断。
2. **`scripts/stress_process_exits.py`**
   - 保留原有 `process has died` / `finished cleanly` 扫描；补充检测：若 `launch.log` 中出现 `[stress] stopping stack` 标记，但在其后未出现任何子进程正常退出回执（`signal_handler` 或 `process has finished cleanly`），或同级诊断 `wrapper.log` 出现 `ros2 launch` 被杀的记录，明确判异常。正式阶段 5 不生成该文件，由压测脚本把启动进程提前退出/被杀的诊断写入 `launch.log` 并保留原非零状态，使当前分析器调用可以读取。保留旧日志兼容，并区分脚本自身的正常关栈与提前退出。
   - `LAUNCH_FAILURE` 继续匹配 `^\[stress\] ros2 launch (?:exited before shutdown|killed) rc=\d+$`；超时强杀沿用 `killed rc=` 行，`scripts/test_static_audit_fixes.py` 以该行作为强制杀死反例，不新增 `forced kill` 正则分支。
3. **`scripts/fleet_traffic_stress.py`**
   - 记录 `/traffic/state` 与各车 `/<robot>/odom` 最近一次真实回调单调时间；在 1 Hz 采样循环中若已进入运行态且 `/traffic/state` 或全部车辆里程计连续超过阈值（如 `15s`）无任何新消息到达，标记采样失活并提前以非零退出码终止，不再盲目复写旧缓存并返回 `rc=0`。

## D3. `mission_runner_node.cpp` 纯结构分文件设计

采用**内部私有头 + 5 个领域 `.cpp` 编译单元**（不新建外部公共头、不改变 `MissionRunnerNode` 单线程执行器与成员变量语义）：

| 文件（位于 `src/robot_tasks/src/`） | 职责边界 | 预计行数 |
| --- | --- | ---: |
| `mission_runner_node.hpp` | `class MissionRunnerNode` 内部声明、数据结构与成员定义（仅 `src/` 内部 `#include`） | ~450 |
| `mission_runner_node.cpp` | 构造函数、ROS 实体注册、主任务队列/派发/导航执行回调、`main()` | ~1,400 |
| `mission_runner_fleet.cpp` | 车队状态维护、远程车队任务控制、操作员快照聚合 | ~1,200 |
| `mission_runner_station_orders.cpp` | 站点运输工单、批量下单/取消、Nav2 路径估时缓存、装卸确认与短拣 | ~1,500 |
| `mission_runner_facility_scenario.cpp` | 场景任务/工作流、设施动作、回桩与底盘状态处理 | ~1,300 |
| `mission_runner_restart.cpp` | 重启持久化、状态恢复、导航目标观察与跨层控制请求 | ~1,200 |

- 同步更新 `src/robot_tasks/CMakeLists.txt` 中 `mission_runner_node` 可执行目标的源文件列表。
- **严禁事项**：不得在拆分过程中改写函数逻辑、不得将 `MissionRunnerNode` 改为 `MultiThreadedExecutor`、不得修改任何 `.srv`/`.msg` 接口或服务名。

## D4. 探针与验证策略

- `scripts/check_mission_restart_reconciliation.py` 保留 `d16`、`dispatcher`、`rollback`，新增 `cancel-atomic`：把 `mission-v1.new` 临时置为目录，逐一触发 Workflow 取消、Batch 取消、共享入队抢占、忙时回桩、裸取消和空闲直接回桩。`CancelQueuedMission` 按 ID 取消队列项与按 ID 取消已暂停活跃任务必须拆成两组独立配对，不得修改 `PlanQueuedMissionCancel` 的互斥分支语义。七个入口均做失败/成功配对断言：失败时检查响应、队列/暂停/profile 回滚、无 cancel/无新 goal/无资源释放、committed checkpoint 字节不变、hold 与 generation 保留；成功时检查预期副作用恰好一次、资源与终态正确、hold/generation 不回退。补写探针时同步既有 `rollback` 用例对回桩失败响应的旧文本断言，使其与当前服务契约一致。
- 成功路径移除故障后复跑，使用 Linux inotify 统计 `mission-v1.new` 创建与 `mission-v1` 替换，要求每个入口至多一次同步真实写盘，缓存命中零写盘；同时源码静态复审确认每个事务只有唯一显式候选提交点，并逐一证明提交后 `SetState/PublishState` 引起的隐式 `PersistRestartState()` 全部命中 `last_saved_`，不得仅以 inotify 代替调用路径审查。空闲直接回桩在服务返回点采样，将 goal accepted 后异步写回 UUID 的窗口与同步写盘分开统计。
- `PlanStationTransportCancel` 的终态拒绝是正常 busy 状态不可达的防御分支：不修改 `station_transport_workflow_test.cpp`，不新增测试文件或生产故障钩子，也不在公开 ROS 探针中构造非法“活跃但终态”状态；由 Qoder 对 `PlanStationTransportCancel` 终态拒绝和调用方 hold-only/ERROR 路径做源码静态复审验收。
- `src/robot_tasks/test/mission_restart_store_test.cpp` 继续覆盖序号上界；`parked_task_checkpoint_test.cpp` 通过最小 friend 测试访问缝把私有 `checkpoint_` 设为纯文件名，在临时目录 `chdir` 后调用 `SyncDirectory()`，直接验证空父路径回退 `"."`。CWD 切换与恢复必须由测试内局部 RAII 守卫完成：切换前用 `std::error_code` 校验，析构时用不抛出的 `current_path(original, error_code)` 恢复，异常路径也不得污染后续测试。Qoder 另在临时副本中仅移除该回退，编译同一回归并确认其失败，以证明测试能区分旧实现；`agent_request_test.cpp`、`agent_lease_test.cpp`、`task_stop_observation_test.cpp` 与 `scripts/test_static_audit_fixes.py` 覆盖各自成功和失败反例。
- R5A 起，Codex 在三文件施工结束后必须执行一次 Mac 侧自验：`git diff --check`、探针 `py_compile`、`python3 -B -m unittest scripts/test_static_audit_fixes.py`、全部 5 个 `lint_*.py`、逐份 `bash -n`，并把命令、退出码、日志路径和关键证据写入 `verification_runs`。Codex 不运行 VM 构建、ROS 探针或正式夜跑；Qoder 仍独立执行 Mac 门禁、VM build/test 与四组 ROS 探针，Codex 自验不能代替验收。
- VM 恢复 SSH 后先核对残锁 PID `2543473` 与相关进程，再同步 tracked 加未忽略新增文件到隔离工作区；`ROS_DOMAIN_ID=226` 执行全量 `colcon build/test` 与四个 ROS 探针。VM 不可达时测试阶段保持 `BLOCKED`，不得写成通过。

## D5. 实施切分与派单约束

- R4 的唯一返工已派发并终态失败，`rework_used=true`，该历史不得改写为“未使用返工”，也不得自动重开同一返工循环。R5 单文件补充方案因两份独立审查 `REWORK` 停止；用户随后逐行确认两项缺陷，并明确开启 R5A 三文件修复轮。R5A 是用户新授权的限定修复，不被称为第二次自动返工，不增加派单轮次，也不改变 R4 历史结论。
- R5A 已零改动结束；本次用户委托恢复后开 R5B 新作业，旧作业与已消费的返工原样保留。R5B 白名单继续严格限定为以下 3 文件，均为原 22 文件严格子集；其余 19 个原 22 文件范围在本轮派单前后必须保持冻结哈希与模式不变：
  1. `src/robot_tasks/src/mission_runner_restart.cpp`：R5A 原方案要求 `PersistRestartState()` 保存失败时仅在 `!dispatch_held_` 分支同时置 hold 并递增 generation，但 Codex 施工前证明该自增会被 `RequestActiveMissionCancel()` 在失败回滚 `:255` 覆盖。R5B 在同一文件去除该失败回滚赋值和其不再需要的快照变量，令安全 hold/generation 独立于业务回滚。保留候选因操作员暂停建立 hold 的分支。
  2. `src/robot_simulation/test/parked_task_checkpoint_test.cpp`：为现有空父路径回归增加局部 RAII CWD 守卫，切换前以 `error_code` 校验，析构以不抛出方式恢复。
  3. `scripts/check_mission_restart_reconciliation.py`：补齐按 R5 拆分后的 `cancel-atomic` 场景与七入口失败/成功配对，并同步既有 `rollback` 回桩错误文本；不得修改 `PlanQueuedMissionCancel` 语义。
- 统一按相对 22 文件首轮未提交基线的非空新增/删除增量计量：P1-01 生产代码 ≤300 行；两项次要修复及既有单测 ≤80 行；生产合计 ≤380 行；`cancel-atomic` 探针单独 ≤240 行且全单合计 ≤540 行，组合上界取更严格者。空行不计，基线不得替换为 HEAD。300 与 540 为用户明确裁定；80 与 380 为保留当前 66/335 行增量的派生分类上界。R5B 收包后重新计量，任何分类超限即停止并升级。
- Qoder 收包后按原 22 文件基线 SHA-256 机械核对：本作业只允许上述 3 文件相对派单前快照变化，其余 19 文件零变化；任一哈希变化即 `ESCALATED`。Codex 完成实现后执行 D4 所列 Mac 自验并记录非空 `verification_runs`；Qoder 再独立执行范围审查、正确性测试和代码审查，任何一步失败均不进入 VM/ROS 或夜跑。
- 正式共同夜跑仍是提案级单独授权门。本轮由用户在恢复时重新委托本提案完整交付；设计复审、静态门禁、VM 与 ROS 专项通过且最新主线冻结条件满足后，按本轮授权组织一次正式共同夜跑。`tasks.md` 末项 4.2 在匹配 `source.manifest` 且 `postcheck.json` 零问题前保持未勾选。
