# OpenSpec 核验记录

## 设计阶段核验（2026-11-28，待外部 Agent 独立复核）

- **基线**：`main@5136aaf258aa347b05ef2c3d535133dd01b27092`（独立 worktree `/Users/mima0000/CLionProjects/robot-worktrees/post-merge-hardening-and-split`，分支 `neon/post-merge-hardening-and-split`）。
- **范围确认**：
  - 6 项 P1（`P1-01`、`P1-02`、`P1-03`、`P1-04`、`P1-07`、`P1-10`），零 `.srv`/`.msg` 接口改动；
  - 3 项压测基建盲区（`run_fleet_traffic_stress.sh`、`stress_process_exits.py`、`fleet_traffic_stress.py`）；
  - `mission_runner_node.cpp`（7,198 行）按私有头 + 5 个领域 `.cpp` 纯结构分文件；
  - 末项 `4.2` 单列正式共同夜跑验收并保持未勾选。
- **待外部 Agent 复核项**：
  1. 核对 `design.md` 锚点与 7 段式 `apply-brief.md` 白名单是否精确无遗漏；
  2. 核对是否建议先以单张施工单执行，或按“P1+压测 / 分文件”拆成两次 Dagu 派单；
  3. 复核通过后再通过 Mac Dagu (`dagu/codex-apply.yaml`) 派给 Codex 施工。

## 独立设计核验（2026-11-28）

结论：设计与施工单需对齐后再派单。两个检出均为 `5136aaf258aa347b05ef2c3d535133dd01b27092`，目标分支为 `neon/post-merge-hardening-and-split`。目标 worktree 只有 OpenSpec 文档；任务 0/6，末项 4.2 待正式共同夜跑。OpenSpec 严格校验 8/8，通过 5 项静态门禁（接口覆盖 163/163）、逐份 Shell 语法检查、Python 编译和施工单格式预检。`skip_specs: true`，规格差量核验不适用；实现、实机验证和后置独立审计待施工。

### P1-01 源码追踪

以下行号均基于 `5136aaf` 的 `src/robot_tasks/src/mission_runner_node.cpp`。

| 路径 | 入口与失败边界 |
| --- | --- |
| 直接队列及工作流写入 | `CancelQueuedMission:1121`、`CancelWorkflow:1168`、`PauseWorkflow:1209`、`ResumeWorkflow:1255`、`ReprioritizeQueuedMission:1330`、`ReprioritizeBatch:1357`、`CancelStationOrderBatch:4449`。回滚须覆盖变更前的队列和工作流暂停集合，取消导航、释放资源、发事件等副作用须晚于持久化成功。 |
| 共享入队 | `AdmitQueuedMissions:5266` 吞掉保存失败，随后设置启动标志并可发起抢占。直接调用者为 `EnqueueMission:1077`、`PreemptMission:1383`、`SubmitTransportOrder:1722`、`RequestDocking:2973`、`ExecuteFacilityAction:3640`、`SubmitStationTransportOrder:4271`、`SubmitStationSequenceTask:4509`、`RequestCharging:4627`。还需核对 `SubmitOrder` 的运输、场景和 VDA5050 转发，`SubmitFleetStationTask` 本车分支，`SubmitStationOrderBatch` 逐单聚合，`RequestOpportunityCharging` 以及经 `QueueFulfillmentStationSequence` 入队的履约路径。站点工单先写执行表，多个调用者先增序号。逐单批量响应须保留既有部分成功语义。 |
| 回桩 | `QueueDockMission:5485` 经 `SetState:6814 → PublishState:6844` 已间接保存，缺的是可检查的保存结果。核对 `RequestDockReturn:5494` 的抢占和等待显式放行两个入队分支、内部自动回桩调用以及 `ApplyMissionResultPostActions:6283`。失败时服务返回失败，内部路径保留可见诊断。 |
| 暂停及车队远控 | `PauseMission:6304`、`ResumeMission:6320` 与工作流入口共享 `UpdateSequencePause:6578`；持久化涉及 `paused_`、工作流暂停集合与导航暂停修订。定位/障碍和自动恢复也共用该函数，须明确安全停机路径与业务请求失败的处理边界。`UpdateRemoteTaskState:1895`、`SubmitFleetStationTask:2139` 的远端分支已有局部回滚，自动任务 ID 的序号推进需一并核对。`SaveConfirmedRemoteReceipt:6688` 需明确落盘失败后留在内存的回执及已执行的远端动作如何处理。`TakeQueuedMission:5349` 已有队列回滚。 |

`PersistRestartState:6652` 失败会置 `dispatch_held_=true`，且在禁用检查点或等待重启对账时走成功返回的短路。施工单应明确保留故障保持、重启对账保护和安全暂停，并给出能验证实际服务失败响应、内存回滚和未触发外部副作用的测试。

### 锚点、白名单和验证配方

- P1-04 的生产调用在 `fleet_robot_agent_node.cpp:791`。施工单要求在该处传入 `pose_.yaw`，而确认范围写的是该文件仅修 P1-07。两项要求须先统一。
- P1-07 的函数在 `fleet_robot_agent_node.cpp:1650`；车队状态失败会从响应回调立即重试，远程任务失败原本就等后续 Tick。成功回调中继续推进的行为需保留。
- P1-10 的真实恢复锚点是构造函数的 `mission_runner_node.cpp:279` 和存量队列读取 `ReportRestartState:6773`。检查点队列当前留在 `recovered_state_`，处于对账保护中。序号高水位核对须明确使用检查点数据及边界值处理，避免把检查点旧队列接回活动调度。
- P1-02 的 `Save` 从 `parked_task_checkpoint.hpp:83` 开始。须说明 `rename` 后父目录 `fsync` 失败的返回和调用方处理；此时磁盘上可能已可见新文件。
- 白名单解析为 19 条唯一合法路径。5 个编译单元及 `src/robot_tasks/CMakeLists.txt` 在列。按 `robot_guard.py verify-change` 的路径与唯一文件名匹配规则预查，`scripts/test_static_audit_fixes.py`、`src/robot_simulation/test/parked_task_checkpoint_test.cpp`、`src/robot_simulation/test/task_stop_observation_test.cpp`、`src/robot_tasks/test/mission_restart_store_test.cpp` 原设计包未列出，此处已补记四条路径供守卫匹配。现有 `mission_restart_store_test` 只接检查点存储头文件，施工单还需给出节点服务回滚、序号恢复和 P1-07 退避各自的测试入口与编译接线，才能确认最终白名单齐备。
- 阶段 5 外层输出为阶段目录下的 `stress_*.out`（由 `scripts/nightly.sh:336` 重定向），阶段 7 冒烟外层输出为 `stack.out`；同级 `wrapper.log` 只在已有诊断跑次有证据。施工单需明确正式路径的退出证据从哪里取得，以及新鲜度阈值中的里程计判定粒度。任务 4.1 要全量单测，施工单只选择两个包；`bash -n scripts/*.sh` 需改为逐份检查，并纳入任务中列出的 OpenSpec 与守卫检查。

### PR #13 基线核验

GitHub PR #13 已合并，目标提交为 `5136aaf258aa347b05ef2c3d535133dd01b27092`，两条 CI 均成功。正式夜跑 `0355FtYr69MW3ThcBLkzXp` 8/8 PASS，以证据目录里的清单对 VM 冻结工作区重算 1,016/1,016 个文件哈希，零差异；`postcheck.json` 为 `issues: []`。冻结清单中 `src/`、`scripts/`、`tools/`、`dagu/` 共 759 个文件与合并提交逐个一致。VM 上两个指定修订的控制目录均无 `checks.jsonl`。七份归档任务均全部勾选，其中四份仅在其现有任务及核验材料中写验收，没有采用单列的统一末项措辞。主检出的 `robot-dagu-nightly` 归档和 `nightly-observation` 规格是本地未跟踪文件，主检出严格校验 10/10。

## 派单前设计核验与施工跟踪

- 用户确认 P1-04 在车队代理追加一处 `pose_.yaw` 接线。代理节点其余改动限 P1-07，保持完整源文件。
- 已将入口表、持久化副作用顺序、恢复序号来源、实际压测退出日志和验证命令同步到设计与施工单。新增三条验证路径：`scripts/check_mission_restart_reconciliation.py`、`src/robot_simulation/include/robot_simulation/agent_request.hpp`、`src/robot_simulation/test/agent_request_test.cpp`。施工单 22 条路径与 OpenSpec 全匹配，严格校验 8/8，预检通过。VM 锁检查时空闲，缺陷账本无熔断记录。
- Mac Dagu 施工标识 `20261128-213341-post-merge-hardening-and-split`，准备于北京时间 2026-11-28 21:33:42。首轮估算 30 分钟，预计 22:03 复查。编译单测基线约 5 分钟，余量用于六项修复、接线拆分、脚本及测试编写。施工目录和日志为 `/tmp/robot-handoff-post-merge/20261128-213341-post-merge-hardening-and-split`，完成判据为 Dagu 三步执行成功、白名单零违规、结构化回执与原始测试日志齐备。随后执行独立审计；4.2 等待另行授权的正式夜跑。

## 首轮 Dagu 施工实测

- Mac Dagu 首轮于北京时间 21:51 收包，preflight / apply / collect 全通过，结构化回执为 completed，22/22 路径无白名单越界。实测证据目录 `/tmp/robot-handoff-post-merge/20261128-213341-post-merge-hardening-and-split-verification`；两份回执在 `/tmp/robot-handoff-post-merge/20261128-213341-post-merge-hardening-and-split`。主控在 21:54 重核目标 HEAD、Guard 22/22、零接口增删，及 22 个修改文件在 VM 与本机的 SHA-256 完全一致。
- VM 域 226，首轮编译因拆分后重复声明默认参数失败，修正后 21/21；全量单测 730/730，无错误、失败或跳过。真实 ROS 故障注入验证取消、入队、抢占、手动回桩和暂停在保存失败时返回失败，队列、控制动作与检查点保持原状态，恢复写入后暂停可成功。D16 和 dispatcher 重启探针均通过。
- 静态门禁五项全绿（接口 163/163），127 份 Shell 脚本逐份校验，Python 编译通过，OpenSpec 严格校验 8/8。施工 Mac 离线测试 18/18；主控第一次复跑遇本机代理影响旧回调测试及新包装脚本夹具一次超时。明确 localhost 绕过代理后全套串行复跑 18/18（`coordinator-python-tests.log`），包装脚本夹具单独复跑通过。
- 已开始 `neon-check` 独立审计。审计结论前 0/6，正式共同夜跑与末项 4.2 待后续验收。

## 首轮独立审计与额度接续

- 首轮 `neon-check` 判定 REWORK。仅取消活跃已暂停任务且队列不变时，队列快照触发缓存短路，后续清暂停失败仍发取消；工作流、批量取消、共享入队抢占及忙时回桩有同类双落盘窗口。空闲且未 held 的回桩会在初始快照持久化失败后仍发送导航目标。现有回滚探针未覆盖这两条分支。独立审计同时核实 22 路径、72 个服务名及类型一致、单线程 spin、OpenSpec 8/8 与实机日志。
- 首轮 Dagu 已终结。已登记缺陷账本 P1-01 第 1 轮 persists，无新增已证实缺陷链。返工单为 `/tmp/robot-handoff-post-merge/20261128-213341-post-merge-hardening-and-split/rework-brief.md`。继续沿用同一 worktree、分支和 HEAD，22 个业务路径及先前 OpenSpec/账本均处于未提交状态，0/6。主检出本地收尾保留。
- 返工前检查 Codex，5 小时剩余 9%，北京时间 2026-11-29 00:46:34 重置，周剩余 70%。在此处暂停新增施工。恢复第一步核对额度、worktree、HEAD、git status、账本及 VM 锁，取原 return-bundle 的 session_id，在新的外部运行目录复制原 apply-brief，并以原 22 条白名单调用同一 Mac Dagu，用 RESUME_SESSION_ID 和 REWORK_BRIEF_FILE 执行唯一一次返工。核实返工的实际文件哈希与测试日志，交 neon-check 第二次独立审计。正式共同夜跑仍需单独授权，4.2 保持未勾选。
- 已建立原对话一次性接续 `robot-3`，计划北京时间 2026-11-29 00:47，返工尚未派单。

## 范围 2 设计修订与唯一 Gate 结果（2026-11-29）

- 用户提供“范围 2 修改设计文档”，要求将 P1-01 单次原子提交、`run_fleet_traffic_stress.sh` cleanup 修复、`SyncDirectory()` 空父目录保护及 Gate 验证策略同步到 OpenSpec。本轮只修改规划工件，未修改实现、未派 Dagu、未启动夜跑。
- 唯一 convergence gate 判定 `NO-GO`：6 文件返工单元明显超过 20–40 行指导值且无总行数上界；Planner 拒绝分支无法由现有公开 ROS 探针到达；静态 `.new` 目录故障不能证明“首次保存成功、第二次保存失败”窗口已消除；直接回桩 UUID 异步写盘需与同步写盘分离计数。结果保存在运行目录 `swarm/convergence-result.md`。
- R2 当时拟采取的处置（已被 R3 取代）：曾计划让 Planner 拒绝复用既有 `station_transport_workflow_test.cpp`；R2 Gate 证实该文件并无取消测试，R3 改为不可达防御分支源码静态复审，不修改该文件。
- 两项次要稳健项均位于原 22 条白名单：`scripts/run_fleet_traffic_stress.sh` 与 `src/robot_simulation/include/robot_simulation/parked_task_checkpoint.hpp`，测试沿用 `parked_task_checkpoint_test.cpp`。
- 后续施工单必须拆分公共原语、入口接线、回桩和探针，并给出总 diff 行数上界；无法满足时保持 `NO-GO`。所有派单使用持久恢复 Apply Brief，不再引用已丢失的 `/tmp` 路径。
- R2 派单前设计冲突曾收口为：单次返工派单内部分六阶段；生产代码 ≤240 行、探针 ≤240 行、总 diff ≤480 行。R3 已取消阶段 20–40 行口径并改为 180/60/240/240/480 分类预算；D2 超时强杀仍输出 `[stress] ros2 launch killed rc=`，保留既有分析器正则。空闲直接回桩在清临时 checkpoint ID 后至 `SetState("STARTING")` 前不得修改快照编码字段。
- 用户追加硬授权门：任何 Codex 派单前必须再次阻塞并明确告知，只有用户明确说“派单/开始”后才可执行。`rework_used=false`，4.2 保持未勾选；正式共同夜跑、提交、推送、PR、归档仍需各自授权。

## R2 独立收敛 Gate（2026-11-29）

- 用户明确授权“允许修改、派 Codex、Gate 重跑”后，Qoder 冻结当前 22 文件首轮未提交基线，生成 SHA-256 manifest，并建立按 `git diff --no-index --unified=0` 统计非空新增/删除行的 240/240/480 增量计量脚本；零增量 preflight 通过。
- 独立并行蜂群：`convergence-gate-r2=NO-GO`，`verification-planner-r2=REWORK`。结果保存在运行目录 `swarm/convergence-result-r2.md`，首个 Gate `NO-GO` 原样保留。
- 核心阻塞：`design.md:70` 声称既有 `station_transport_workflow_test.cpp` 覆盖终态 Planner 拒绝，但该文件实际只有 SubmitGate 测试；`PlanStationTransportCancel` 的终态拒绝无法由正常 busy 状态或公开 ROS 探针到达，补永久测试会超出当前白名单。
- 其他阻塞：六阶段 20–40 行目标口径不一致；返工单 10 文件范围仍有文字例外，Dagu 只机械检查原 22 文件；故障注入/写盘计数、hold/generation、stress cleanup 和相对路径回归判据仍需补强。
- 按 cooperation-skill 硬停止规则，不派发 Dagu、不修改 `rework_used=false`、不消费唯一返工、不自动重开设计或计划审批。未夜跑、未提交、推送、开 PR 或归档；4.2 保持未勾选。

## R3 四点规划修订与独立 Gate（2026-11-29）

- 白名单维持 10/22；终态 Planner 拒绝改为正常 busy 状态不可达防御分支，不修改 `station_transport_workflow_test.cpp`，由源码静态复审验收。
- 删除六阶段 20–40 行硬要求，改为相对 22 文件基线非空增量：P1-01 生产 ≤180、次要修复及单测 ≤60、生产合计 ≤240、探针 ≤240、全单 ≤480。
- 删除返工单范围例外；Qoder 收包后机械核对 22 文件基线 SHA-256 与模式，其余 12 文件必须零改动。
- 外部计量工具已通过零增量 preflight 和锁定文件负向自测；OpenSpec 8/8、Guard 22/22、`git diff --check`、缺陷链 `escalate=false` 均通过。
- 独立 `convergence-gate-r3=NO-GO`；`verification-planner-r3` 被用户中断，未执行、不计入通过证据。结果保存在运行目录 `swarm/convergence-result-r3.md`，前两次 `NO-GO` 原样保留。
- 剩余阻塞一：`Open()` 总是把 checkpoint 设为 `directory/"parked"`，公开 API 无法构造空父路径；临时目录 `chdir` + 纯文件名不能区分旧 `SyncDirectory()` 实现，且成员/函数均为私有。需要在 10 文件内找到可触发空父路径的回归方案，或先取得测试缝/扩范围授权。
- 剩余阻塞二：`SetState → PublishState → PersistRestartState` 必然产生隐式持久化调用，字面“源码唯一调用点”不成立；应改为“每事务唯一显式提交点＋全部隐式调用缓存命中复审”，同步工件后再 Gate。
- 按 Skill 硬停止规则，不派 Codex、不修改实现、`rework_used=false`；未夜跑、未提交、推送、开 PR 或归档，4.2 保持未勾选。
- Gate 结果落盘后复验：`openspec validate --all --strict` 8/8、`robot_guard.py verify-change` 22/22（`uncovered=[]`）、`git diff --check` 通过，`check-defects` 为 `escalate=false`。这些结果只证明规划/覆盖门禁通过，不改变 R3 `NO-GO`，也不授权派单。

## R4 补决与独立 Gate（2026-11-29）

- 用户在 R3 `NO-GO` 后批准“最小测试缝，保持 10 文件”：仅在既有 checkpoint 头文件声明 friend 测试访问结构，在既有单测中直接构造空父路径；Qoder 另以仅移除回退的临时副本编译同一回归，确认负向对照失败。
- 用户在 R3 `NO-GO` 后批准“显式提交＋隐式缓存命中”：每个事务只有一次显式候选提交，提交后 `SetState/PublishState` 的隐式 `PersistRestartState()` 必须全部命中 `last_saved_`，结合 inotify ≤1 与源码调用路径复审验收。
- 独立 `convergence-gate-r4=GO`，`verification-planner-r4=PASS`；结果保存在运行目录 `swarm/convergence-result-r4.md`。`unit_size_check=PASS`、`nightly_scope_check=PASS`；验证规划 PASS 不代表实现或测试通过。
- Gate 前复验：OpenSpec 8/8、Guard 22/22、`git diff --check`、缺陷链 `escalate=false`，22 文件基线实现增量为 0、其余 12 文件零改动。
- 用户随后明确要求继续未完成阶段，并包含唯一返工派单、一次正式共同夜跑、提交/推送/PR、CI 通过后合并 `main` 与 OpenSpec 归档；实际派单仍须完成 HEAD/锁/工具/唯一 session preflight。
- 首次、R2、R3 `NO-GO` 均原样保留；当前 `rework_used=false`，尚未派 Codex，4.2 保持未勾选。

## R4 派单前 preflight 阻塞（2026-11-29）

- 北京时间 03:07 复核 HEAD/分支、`git diff --check`、22 文件零增量、缺陷链 `escalate=false`、恢复 provenance 唯一 session、Codex 登录/认证/provider、Dagu `2.27.0` 与原 Apply Brief 七段式 helper preflight，均通过。
- VM SSH `ubuntu@172.16.255.133:22` 单次连接超时（退出码 255），无法读取当前 `~/.robot-nightly.lock`、正式夜跑相关进程和隔离工作区；不得沿用上一轮 stale-lock 结论。
- 按 cooperation-skill 工具不可用硬停止规则，Unit 8 为 `BLOCKED`：未启动 Dagu、未置 `rework_used=true`、未修改实现、未夜跑、未提交/推送/PR/归档。
- 冻结证据：运行目录 `verification/dispatch-preflight-r4.md`、`verification/delta-dispatch-preflight-r4.json`、`verification/post-gate-hashes-r4.json` 与 `task-queue.md`（状态 `BLOCKED`）。恢复 VM 只读检查并重新 preflight 全绿后才可派单；再次异常不自动重试。

### Mac 宿主机复验与 VM 恢复入口

- 北京时间 03:12，Mac 上 `vmrun -T fusion list` 显示 `Total running VMs: 0`，且未发现 `vmware-vmx` 进程。用 4 秒连接超时复验 `ubuntu@172.16.255.133:22`，仍返回 `Operation timed out`。当前无法核验来宾夜跑锁、进程和隔离工作区。
- `lm-worker-1.vmwarevm/vmware.log` 末条记录为北京时间 02:37:43 的 `Caught signal 15`。此前约 02:36 曾通过 SSH，之后 VM 进程已退出。发出信号的进程及退出原因待查。
- 恢复时先从 Fusion 界面启动 `lm-worker-1`，保持会话打开，确认 `vmrun list` 持续列出该 VM，并通过原 SSH 地址核对主机名。若地址变化，先核对实际来宾 IP 和主机身份。连通后检查 `~/.robot-nightly.lock` 的实际 `flock` 持有状态、文件内 PID 对应的进程、正式夜跑相关进程及隔离工作区 `/home/ubuntu/robot-dagu-workspaces/post-merge-hardening-and-split/workspace`。保留锁文件；如有占用或证据不一致，保持阻塞。
- 目标分支 `neon/post-merge-hardening-and-split`，HEAD `5136aaf258aa347b05ef2c3d535133dd01b27092`，`git diff --check` 通过。上述为 03:12 的历史阻塞快照；当时队列为 `BLOCKED`，`rework_used: false`，任务 0/8，未启动 VM、未执行派单。

### VM 恢复与 Unit 8 放行（2026-11-29 03:16 北京时间）

- 用户恢复 `172.16.255.133:22` 后，只读检查确认主机名 `lm-worker-1`；`~/.robot-nightly.lock` 仍为 `2543473`，该 PID 不存在，且无 `robot-nightly.yaml`、`nightly.sh`、`run_acceptance_baseline.sh` 正式夜跑进程；隔离工作区存在。未删除 stale 锁。
- 同步复核 HEAD/分支、`git diff --check`、22 文件零增量、缺陷链 `escalate=false`、唯一 session、Codex 登录/provider（doctor `0 fail`）、Mac/VM Dagu `2.27.0` 与原 Apply Brief helper preflight，全部通过。
- Unit 8 阻塞关闭，`task-queue.md` 进入 `TASK_QUEUE_READY`；恢复证据为运行目录 `verification/dispatch-preflight-r4-resumed.md`。Dagu start 前先置 `rework_used=true`，只允许一次返工派单；4.2 仍未勾选。

### 唯一返工终态与升级（2026-11-29 03:24 北京时间）

- Dagu `0355aGaGFDuf92WDV6c7io`：`preflight=succeeded`、`apply=succeeded`、`collect=failed`；回执 `status=blocked`、`verification_runs=[]`，`return-bundle.json passed=false`、白名单越界为空，HEAD 未变。
- Codex 阻塞原因：`rework-brief §2.7 场景 1` 要求按 ID 同时取消已暂停活跃任务并改变队列，但 `mission_queue.cpp:233-241` 移除队列项后直接返回，只有未移除分支才在 `:244-250` 设置 `active_cancel_requested`；组合场景在既有服务语义下不可达。
- 部分施工涉及 9 个许可文件；`cancel-atomic` 七入口探针未实现，既有 rollback 探针仍断言旧回桩文本。
- 相对首轮基线：P1-01 生产 269>180、生产合计 335>240、次要修复及单测 66>60；12 个锁定文件零变化。结果见运行目录 `verification/rework-outcome-r4.md` 与 `verification/delta-post-blocked-rework-r4.json`。
- 当前判定 `ESCALATED`：唯一返工额度已耗尽，不二次派单、不运行 Qoder 测试、不启动正式夜跑、不提交/推送/PR/合并/归档。缺陷账本新增 `P1-01 / round 2 / persists`；部分实现保留，未自动回滚。

## R5 规划修订、Mac 门禁与只读审查（2026-11-29）

- 用户裁定保留 R4 的 9 个已改文件，保持 `PlanQueuedMissionCancel` 既有互斥语义；`cancel-atomic` 场景 1 拆为按 ID 取消队列项与取消已暂停活跃任务两组独立配对。
- 预算改为 P1-01 生产 ≤300、全单 ≤540；次要/单测 ≤80、生产合计 ≤380 是保留当前 66/335 行增量的派生分类上界，探针仍 ≤240 且受合计约束。R5 机械重测为 269/66/335/0/335，全部通过，12 个锁定文件零变化；当前生产增量使最后一文件最多 205 行。证据：运行目录 `verification/delta-r5-pre-probe.json`、`verification/r5-pre-probe-freeze.json`。
- Mac 本地门禁通过：`test_static_audit_fixes.py` 19/19、5 个 lint、127 个 Shell 脚本 `bash -n`、`py_compile`、`git diff --check`、`check-defects`；证据：运行目录 `verification/r5-mac-local/`。该结果不证明 C++ 编译、ROS 行为或夜跑通过。
- OpenSpec `post-merge-hardening-and-split --strict` 通过；`robot_guard.py verify-change` 覆盖 22/22、`uncovered=[]`。只证明规划可解析和修改路径被覆盖。
- 两份独立审查均已回收，verdict 均为 `REWORK`。次要修复审查发现 `parked_task_checkpoint_test.cpp:38-44` 修改测试进程 CWD 后缺少 RAII 异常安全恢复，可能污染后续测试；结果在 `swarm/failure-mode-review-r5-secondary.md`。
- P1-01 C++ 审查发现高优先级不变量缺口：`mission_runner_restart.cpp:386-413` 的 `PersistRestartState()` 失败新置 `dispatch_held_` 时未递增 `dispatch_hold_generation_`，普通取消、运输终态和直接回桩等路径可能沿用旧 generation，削弱 `ReleaseDispatchHold()` 的旧放行令牌防护；结果在 `swarm/code-review-r5-p1-01.md`。两项修复都超出“仅补探针文件”白名单。
- 因此 R5 在审查前置门停止：不派最后一文件、不运行 VM/ROS、不启动正式夜跑、不提交/推送/PR/合并/归档。用户已授权自主推进和备份，但该授权不扩大单文件范围，也不重开已消费的唯一返工。
- 最后一文件 `scripts/check_mission_restart_reconciliation.py` 尚未修改，也未获本轮明确派单授权；不启动 Dagu、不运行 VM/ROS、不启动正式夜跑。4.2 保持未勾选。

## R5A 用户授权三文件修复与 Codex 自验（2026-11-29）

- 用户逐行确认两项审查缺陷属实，并明确授权将 R5 收缩为 3 文件修复轮：`mission_runner_restart.cpp` 补失败新置 hold 的 generation 自增；`parked_task_checkpoint_test.cpp` 补局部 RAII CWD 恢复；`check_mission_restart_reconciliation.py` 补齐拆分后的 `cancel-atomic` 并同步 `rollback` 错误文本。其余 19 个原 22 文件范围冻结。
- 用户新增要求：Dagu 中 Codex 写完代码后验一遍。R5A 据此允许 Codex 执行 Mac 静态/语法/离线单测自验，并要求 `verification_runs` 记录命令、退出码、日志路径与关键证据；Codex 不运行 VM 构建、ROS 探针或夜跑，Qoder 的独立测试与审查不变。
- R4 `rework_used=true` 与失败历史保留；R5A 是用户明确开启的限定修复轮，不改写为第二次自动返工，也不自动重开设计/计划审批循环。
- 规划前完整备份：`backups/r5a-pre-dispatch-20261128T200037Z.tar.gz`，SHA-256 `0e7ef97a571d614cdb7262bb42e5eb5f78eedfeee46e4f8b4a6dc37ad86135e6`，覆盖 1,032 个 worktree 文件和 268 个运行工件。
- 本阶段只同步规划与运行工件；尚未派发 Dagu、运行 VM/ROS、启动夜跑或执行 Git 交付，tasks 仍为 0/8，4.2 保持未勾选。

## R5A Dagu 终态与升级（2026-11-29 04:06 北京时间）

- Dagu `r5a20261128200446`：`preflight=succeeded`、`apply=succeeded`、`collect=failed`；失败信息为 `Apply receipt status is blocked`。
- receipt `status=blocked`、`modified_files=[]`；return bundle `passed=false`、`newly_touched=[]`、`allowlist_violations=[]`；HEAD 未变。
- Codex 在施工前发现：只在 `PersistRestartState()` 保存失败新置 hold 时递增 generation 不满足契约。`RequestActiveMissionCancel()` 在 `mission_runner_restart.cpp:255` 执行 `dispatch_hold_generation_ = hold_generation + new_hold`；当 `new_hold=false` 时会覆盖 `PersistRestartState()` 产生的自增，最终仍可能留下旧 generation。修正该回滚语句需要重新决定设计，超出 R5A 已批准的精确施工契约。
- R5A 零文件改动。对派单前 22 文件 manifest 重算 SHA-256 与模式，`changed_count=0`；证据为运行目录 `tasks/P1-01-r5a-three-file/verification/r5a-baseline-recheck.json`。
- `verification_runs` 只有一次源码 `rg` 复核，退出码 0；用户要求的完整 Mac 静态/语法/离线单测自验未执行。VM/ROS、Qoder 独立复验、正式夜跑和 Git 交付均未执行。
- 当前判定 `ESCALATED`：不自动重派、不直接修改实现、不运行 VM/ROS/夜跑。R4 `rework_used=true` 和 R5A 失败历史均保留；tasks 仍为 0/8，4.2 保持未勾选。
- 终态汇总：运行目录 `tasks/P1-01-r5a-three-file/verification/r5a-terminal-summary.json`；原始 receipt、return bundle、events 和 Dagu 日志保持不变。

## Verification Report: post-merge-hardening-and-split（R5A 当前核验）

### Summary

| Dimension | Status |
| --- | --- |
| Completeness | 0/8 tasks；Spec Coverage / Requirement Implementation Mapping / Scenario Coverage: Not applicable (`skip_specs: true`) |
| Correctness | Not applicable (no ADDED or MODIFIED delta requirements) |
| Coherence | Issues；Design Adherence / Code Pattern Consistency: Not verified（R5 两份独立审查均 REWORK，R5A 因设计冲突 blocked，且未编译/运行 VM 与 ROS 探针） |

### CRITICAL

1. `tasks.md:5` 1.1 未完成：P1-01 候选提交、回滚和副作用顺序尚未通过独立审查与 ROS 验收；审查另确认新置 hold 未递增 generation。
2. `tasks.md:6` 1.2 未完成：空闲直接回桩尚未通过独立审查与故障/成功 ROS 配对验收。
3. `tasks.md:7` 1.3 未完成：P1-10 序号恢复任务保持未勾选。
4. `tasks.md:8` 1.4 未完成：P1-02/P1-03/P1-04/P1-07 及新增回归尚未完成本分支的全量编译、单测和负向对照验收。
5. `tasks.md:12` 2.1 未完成：压测基建修复仅通过 Mac 离线静态审计，尚未完成 VM 与正式验收。
6. `tasks.md:16` 3.1 未完成：编译单元拆分任务保持未勾选，需由当前分支全量 build/test 证明零行为变化。
7. `tasks.md:20` 4.1 未完成：`cancel-atomic` 未实现，VM/ROS、inotify、源码调用路径和最终独立审计未完成。
8. `tasks.md:21` 4.2 未完成：尚未执行正式共同夜跑，也没有匹配的 `source.manifest` 与零问题 `postcheck.json`。
9. `mission_runner_restart.cpp:209-255,386-413` 高优先级：`PersistRestartState()` 失败新置 `dispatch_held_` 时未递增 `dispatch_hold_generation_`；R5A 进一步确认只在 `PersistRestartState()` 自增也不成立，因为 `RequestActiveMissionCancel()` 的 `:255` 失败回滚会在 `new_hold=false` 时覆盖自增。需要重新批准失败回滚设计，当前仍为未解决缺陷。

### WARNING

1. `design.md:68` 要求补齐拆分后的 `cancel-atomic` 并同步 `rollback` 文本；R5A 已授权但 Codex 施工前 blocked，零文件改动，仍无实现证据。
2. R5 的 80/380 分类上界是派生值，已在设计中明确标注；最终验收必须同时满足分类上界和用户明确的 540 总上界。
3. Mac 本地测试全绿不能替代 C++ 编译和 ROS 故障注入；9 文件独立审查、VM 全量测试和四组 ROS 探针仍是硬前置门。
4. `parked_task_checkpoint_test.cpp:38-44` 的 CWD 恢复异常安全审查为 `REWORK`；R5A 已授权局部 RAII 修复，但 Codex 施工前 blocked、零文件改动，仍为未解决缺陷。

### SUGGESTION

- 无。

### Final Assessment

9 critical issue(s) found. Fix before archiving. Spec-dependent checks are not applicable because `skip_specs: true`; Design Adherence and Code Pattern Consistency were not verified because both R5 independent reviews returned REWORK, R5A blocked on a design conflict with zero changes, and no current VM build/test or ROS probe evidence exists. 4 warning(s), no suggestion. R5A Dagu `r5a20261128200446` 已终态失败，原三行 hold/generation 修复被证明不充分；当前 `ESCALATED`，0/8 与 4.2 未勾选状态不变。

## Verification Report: post-merge-hardening-and-split（R4 历史规划修订）

### Summary

| Dimension | Status |
| --- | --- |
| Completeness | 0/8 tasks；Spec Coverage / Requirement Implementation Mapping / Scenario Coverage: Not applicable (`skip_specs: true`) |
| Correctness | Not applicable (no ADDED or MODIFIED delta requirements) |
| Coherence | Issues；Code Pattern Consistency: Not verified (planning-only targeted review) |

### CRITICAL

1. `tasks.md:5` 1.1 未完成：公共三态原子提交原语及六类取消/抢占入口尚未按修订设计实现。
2. `tasks.md:6` 1.2 未完成：空闲直接回桩发 goal 前落盘与 send-only 路径尚未按修订设计实现。
3. `tasks.md:7` 1.3 未完成：P1-10 序号恢复任务保持未勾选。
4. `tasks.md:8` 1.4 未完成：P1-02/P1-03/P1-04/P1-07 任务保持未勾选，`SyncDirectory()` 新回归尚未实现。
5. `tasks.md:12` 2.1 未完成：压测锁门禁、cleanup、退出回执与新鲜度任务保持未勾选。
6. `tasks.md:16` 3.1 未完成：编译单元拆分任务保持未勾选。
7. `tasks.md:20` 4.1 未完成：静态门禁、VM 全量测试、`cancel-atomic`、inotify 与独立审计尚未完成。
8. `tasks.md:21` 4.2 未完成：用户已授权本提案本轮一次正式共同夜跑，但尚未执行，且未取得匹配 `source.manifest` 与零问题 `postcheck.json`，必须保持未勾选。

### WARNING

1. `design.md:9` 要求三态候选提交与无落盘副作用下发；当前 `src/robot_tasks/src/mission_runner_restart.cpp:177` 仍为 `void RequestActiveMissionCancel`，`mission_runner_restart.cpp:68-70` 仍在调用后直接返回成功。需由后续获批施工实现，不得据当前回执判定通过。
2. `design.md:43` 要求 `LAUNCH_REAPED` 与 SIGINT 超时流程；当前 `scripts/run_fleet_traffic_stress.sh:94-105` 仍直接重复 wait/kill。需在任务 2.1 实现并补离线反例。
3. `design.md:25` 要求空父目录回退 `"."`；当前 `src/robot_simulation/include/robot_simulation/parked_task_checkpoint.hpp:209-210` 仍直接打开 `checkpoint_.parent_path()`。需在任务 1.4 实现最小 friend 测试访问缝回归，并由 Qoder 运行移除回退的临时负向对照。
4. `design.md:67` 要求新增 `cancel-atomic`；当前 `scripts/check_mission_restart_reconciliation.py:260` 的 choices 仍只有 `d16/dispatcher/rollback`。需在任务 4.1 实现七入口故障与成功写盘计数。

### SUGGESTION

- 无。

### Final Assessment

8 critical issue(s) found. Fix before archiving. Spec-dependent checks are not applicable because `skip_specs: true`; Code Pattern Consistency was not verified in this planning-only targeted review. `openspec validate --all --strict` 为 8/8 passed，`robot_guard.py verify-change` 为 22/22、`uncovered=[]`，`git diff --check` 通过；这些只证明规划工件可解析且修改路径被覆盖，不证明实现或测试通过。

## R5B 恢复与设计复核

- 用户委托按本交接恢复及推进；R4 与 R5A 终态历史保留，`rework_used=true`。R5A 派单前 22 文件的 SHA-256 和模式逐一重新核对，全部匹配，以当前现场重建新的施工前基线。
- 活跃取消失败只恢复业务字段，剔除 generation 回写。以入口 generation `g` 为基准：未 held 且候选未先置 hold → 保存失败建立 hold 并得到 `g+1`；候选已先置 hold → 失败后保持 `g+1`；入口已 held → 失败后保持 `g`。保存成功继续沿用候选状态，恢复检查点格式和 ROS 接口无变化。
- 设计核验：提案 P1-01、设计 D1/D4/D5、任务 1.1/4.1 与上述三条路径一致。规格按 `skip_specs: true` 跳过。七入口、RAII、19 个冻结文件、增量预算和正式夜跑 4.2 门继续核验。实现、VM、ROS 和夜跑待验证，任务仍为 0/8。

## R5B Mac Dagu、收包和独立核验

- Dagu `r5bholdrollback`，Sol 作业会话 `01a223d0-2584-7000-9121-b73afb092dc4`。preflight/apply/collect 全通过，receipt `completed`。实际变化为 `mission_runner_restart.cpp`、`parked_task_checkpoint_test.cpp`、`check_mission_restart_reconciliation.py`，其余 19 项及 HEAD 不变。
- 开始施工后主控误在 worktree 修改交接文档，Sol 中途范围核验报第四处。主控核对派单前 SHA-256 后精确恢复交接内容，Sol 终次范围检查与 Dagu 收包通过，前两次失败日志保留。施工终态后再更新交接。
- Mac 自验与独立复验：19/19 离线单测、5 个 lint、127 个 Shell 语法、探针 Python 编译、OpenSpec strict、Guard 22/22、`git diff --check` 通过。主控首轮离线测试因环境代理使 localhost 回调失败，设置 `NO_PROXY/no_proxy` 后 19/19 通过。
- 相对首轮基线非空增量为 272/73/345/195/540，各项在通过线内。独立审计 PASS 仅覆盖 R5B 施工契约及 Mac 门，ROS 和 VM 构建/运行单独取证。
- 任务 2.1 的现有 D2 关栈流程另有确认缺陷。用当前脚本关栈函数在 Mac 启动隔离进程组，首进程 SIGKILL 后 wrapper 返回 1 并记 rc=137，但同组子进程仍存活。仅定向清理复现进程组。此项不能用阶段 5 外层清理代替正确性验收。证据在 R5B 运行目录 `verification/stress-orphan-repro.log`。
- 北京时间 04:31 启动 VM 隔离核验，PID 40909，源码清单 1,032 文件，SHA-256 `87f7acd37a65a64cb5165b6095c24d7b1c1df9622e63b36160f7318f1cbbb68b`。输出 `/home/ubuntu/robot-dagu-workspaces/post-merge-hardening-and-split/r5b-verification/output`，预计 04:39–04:41。正式共同夜跑仍待全部前置门通过。

## 压测关栈设计复核

原任务 2.1 内继续修复首进程退出后的同组残留。核对提案、D2、任务 2.1/4.1 采用同一约定：单独回收首进程、单独探测并清理本次进程组、发出强杀时返回非零、分析器契约保留。隔离反例及离线测试需同时验证。该轮只涉及原范围两个脚本，独立结算 R5B 的三文件预算与收包结果，任务未勾选。

## R5B VM 与压测关栈终态

- 北京时间 04:38:38，隔离验证 exit=0。VM 21/21 包构建，21/21 包测试，731 项、0 error、0 failure、0 skip。实际 `d16`、`dispatcher`、`rollback`、`cancel-atomic` 四组均通过，新增探针 8 组、16 个独立夹具包含七入口与 inotify。隔离复制中只移除 CWD 空父路径回退，指定 gtest 如预期失败。复测前后 VM 1,032 文件清单匹配，VM 夜跑锁已复核释放。
- 原始 VM 证据在 `/home/ubuntu/robot-dagu-workspaces/post-merge-hardening-and-split/r5b-verification/output`，关键日志亦复制到 R5B 运行目录 `verification/vm`。随后结束的压测关栈轮只修改两个脚本，当前工作树的编译源和四组探针全部仍匹配该 VM 清单。
- 压测组清理：Hydrogen 实现、Neon-Check 独立 PASS，完整 Mac 离线测试 19/19、lint 5/5、127 个 Shell 逐份语法通过。实际同 PGID 隔离试验中，首进程被杀与首进程先响应 SIGINT 两个场景的残留均已清理，wrapper 返回 1，并如实区分首进程 rc 137/130。日志见 `/Users/mima0000/CLionProjects/robot-cooperation-runs/post-merge-hardening-and-split-20261128T162314Z/tasks/stress-owned-group-cleanup/process-group-recheck.log`。
- 完成校验：任务 1.1、1.2 以源码路径审查和新进程探针闭环；1.3、1.4、3.1 以隔离全量编译和 731 项测试、CWD 负向对照闭环；2.1 以压测离线和实际组进程反例闭环；4.1 以 Mac、VM、四组 ROS 及独立审计闭环。OpenSpec 规格检查按 `skip_specs: true` 跳过。正式 4.2 是唯一待验项，尚无正式 `source.manifest` 与 `postcheck.json`。
- 额度门：北京时间 04:39 阶段边界查询 5 小时剩余 8%、周剩余 55%，5 小时窗口于北京时间 06:12:56 重置。先落盘并暂停新增工作，恢复后重新检查额度、worktree、VM 互斥和远端主线，方可安排一次正式共同夜跑。
- 宿主一次性接续 `robot-4` 已激活并绑定当前 Codex 对话，计划北京时间 06:13；旧会话接续 `robot-3` 保持暂停。

## 正式共同夜跑启动

- 正式夜跑 `pm-hardening-20261129-full` 于 2026-11-29 06:14:14（北京时间）在 VM `lm-worker-1` 启动并持有夜跑锁。Dagu PID `113643`，夜跑 PID `113656`。Dagu 初始 ETA 11:25，北京时间 06:44 首次周期巡检。Mac LaunchAgent 已把实际作业绑定到当前 Codex 对话，到终态投递接续。
- 冻结基线 `origin/main@5136aaf258aa347b05ef2c3d535133dd01b27092`，1,032 文件在 Mac 与 VM 校验均匹配。清单 SHA-256 `dfa84a1aef37af3678bca4470e0e3699320ff6e86c0faad4ca5fdf0b7bd65d24`，本地 `/Users/mima0000/CLionProjects/robot-cooperation-runs/post-merge-hardening-and-split-20261128T162314Z/formal-pm-hardening-20261129-full/source.manifest`，VM `/home/ubuntu/robot-dagu-workspaces/pm-hardening-20261129-full/control/source.manifest`。输出 `/home/ubuntu/nightly/2026-11-29-pm-hardening-20261129-full`，含 `checks.jsonl` 和 `nightly.log`。
- 启动观察为 0/8，通过数随 Dagu 更新。正式任务 4.2 仍开放。终态后核对原生 DAG、8 个阶段的 report、零问题 postcheck、冻结与当前代码哈希后才能关闭 4.2。若失败则保留证据并诊断；本轮只授权一次正式作业。通过后继续 Git/CI、合并和 OpenSpec 归档，归档成功后按规则清理绑定巡检记录，并关闭本轮防睡（LaunchAgent 标签 `com.codex.robot.pm-hardening-20261129-full`，已实测防空闲睡眠断言，最多 6 小时）。

## 正式夜跑终态与定向复验

- 正式作业 `pm-hardening-20261129-full` 于 2026-11-29 11:08:24（北京时间）终结，Dagu `failed`、exit=1、完成 8/8、通过 7/8。阶段 3 仅 `ops:legacy_usage` 失败，109/110；其余阶段通过，编译 21/21、单测 731/731、演示 4/4、压测 6/6、死锁 9/9、Ops 10/10、Alarm 3/3。原始证据在 `/Users/mima0000/CLionProjects/robot-cooperation-runs/post-merge-hardening-and-split-20261128T162314Z/formal-pm-hardening-20261129-full/terminal`，原始 VM 冻结清单 1,032/1,032 仍匹配，正式输出未生成 `postcheck.json`。VM 夜跑锁已释放，本轮 Mac 防睡任务已卸载。
- 原因由 `ops__legacy_usage.log` 和命令跟踪确认。R5B 新加的取消探针通过兼容提交入口准备夹具，触发同一仓库的旧入口静态审计；原失败是单一静态命中。已把夹具改为统一 `/v2/submit_order`，使用 `station_transport`，保留 ID、优先级、站点，显式保持 `start_if_idle=false` 与 `preempt_current=false`，保留全部断言。Neon-Check PASS，核对冻结清单后确认其余代码一致。
- 独立复验除了原冻结代码上的此一脚本修正，仍使用原冻结构建产物。候选对照清单 SHA-256 `86f82dae095775e383af821380bfa9c64f6690732b9adcdba5ff0a59aac4d35d`，复验前后 1,032 文件均匹配。原 `ops:legacy_usage` 在实际 headless `amr_demo` 栈扫描了 24 个 ROS 节点并通过，`cancel-atomic/d16/dispatcher/rollback` 四组全过。Mac 19 项离线测试、5 个 lint、127 个 Shell 检查、Python 编译、OpenSpec strict、Guard 22/22 通过。定向复验证据 `/Users/mima0000/CLionProjects/robot-cooperation-runs/post-merge-hardening-and-split-20261128T162314Z/formal-pm-hardening-20261129-full/terminal/targeted`，VM `/home/ubuntu/robot-dagu-workspaces/pm-hardening-20261129-full/targeted-legacy-usage/evidence`。
- OpenSpec 仍为 7/8。复验通过补齐失败原因的修正证据，正式项 4.2 等待另一次获授权的完整冻结夜跑及零问题后验。现有单次正式授权已用完。源代码和交付记录留在原 worktree，下一轮首步是取得新的正式夜跑授权并重新核对最新 `origin/main`。

## 第二轮正式夜跑已启动

- 用户已重新授权一次正式夜跑。`pm-hardening-20261129-r2` 于 2026-11-29 14:01:56（北京时间）持锁启动，夜跑 PID `458502`，Dagu 启动 PID `458490`。Dagu 初始 ETA 19:12:51，首次周期巡检 14:31:56，已绑定本对话。Mac 防睡标签 `com.codex.robot.pm-hardening-20261129-r2`。
- 基线 `origin/main@5136aaf258aa347b05ef2c3d535133dd01b27092`。冻结 1,032 文件并在 Mac、VM 两端核对，清单 SHA-256 `b17887e944b284794a5d904b67910d1a288d4be4f5a64425c1bb3941020cbe2d`，全部代码与通过定向复验的候选一致。VM 工作区 `/home/ubuntu/robot-dagu-workspaces/pm-hardening-20261129-r2/workspace`，原始输出 `/home/ubuntu/nightly/2026-11-29-pm-hardening-20261129-r2`，本地清单 `/Users/mima0000/CLionProjects/robot-cooperation-runs/post-merge-hardening-and-split-20261128T162314Z/formal-pm-hardening-20261129-r2/source.manifest`。
- 完整八阶段和 `shared-rework` 后验。须核对全阶段通过、`ops:legacy_usage` 和全量 110/110、源码清单匹配及零问题 `postcheck.json`。当前 OpenSpec 7/8。终态复核后按项目规则继续，最后关闭本轮防睡任务。

## 第二轮正式夜跑终态与 OpenSpec 核验

第二轮正式验收 `pm-hardening-20261129-r2` 于 2026-11-29 18:57:02（北京时间）通过，8/8 阶段，退出码 0。编译 21/21，单测 731/731，阶段 3 为 110/110（含第一轮唯一失败项 `ops:legacy_usage`），演示 4/4、压测 6/6、死锁 9/9、调度台 Ops 10/10、Alarm 3/3，任务控制重启 4/4、场景 10/10。

冻结基线 `origin/main@5136aaf258aa347b05ef2c3d535133dd01b27092`，清单 SHA-256 `b17887e944b284794a5d904b67910d1a288d4be4f5a64425c1bb3941020cbe2d`。VM 终态清单 1,032/1,032 无缺失、无偏差；Mac 待交付源码逐项匹配。后验 7 项检查、零问题。归档证据目录 `docs/baseline/nightly/2026-11-29-pm-hardening-r2-evidence/`。VM 锁已释放，本轮 Mac 防睡任务已撤除。

OpenSpec Verify 完成度 8/8。变更显式 `skip_specs: true`，无规格增量。Guard 覆盖 22 个源码和脚本路径，定向探针、独立源码审计、完整夜跑及后验均通过。
