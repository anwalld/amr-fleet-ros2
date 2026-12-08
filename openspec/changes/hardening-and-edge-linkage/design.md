# Design

## 施工门槛（优先于下文草案）

- **R1 · UNLOCKED（2026-12-06 审定）：运动代次生产与交接。** 解锁 2.1 中 `StampedMotionCommand.msg`、4.3 运动代次接线、5.1/5.2 运动部分及 8.1 对应实时用例。
  - **生成端范围**：本期受管带代次生成端仅限 `pure_pursuit_controller_node`；Nav2 保持原无标签 `Twist`（当 `allow_untagged_twist=false` 时门控明确拒收无标签 Nav2），严禁在转发端用当前 `motion_epoch` 重标原始 `Twist`。
  - **代次权威与分发**：`MissionRunnerNode` / `NavigateSequenceServerNode` 为 `motion_epoch` 唯一权威（初始 `0` 永无效，激活 `>= 1`），通过同步服务或确定性通道先通告 `CmdVelSafetyGateNode` 生效再通知生成端开闸。
  - **状态机**：新目标启动、抢占、暂停、取消受理、手动接管、急停均立即递增并失效旧 `motion_epoch`，取消未决期间门控强制输出零速；暂停恢复或接管/急停解除后必须分配新 `motion_epoch`，不得复用旧代次。Action 槽取消接受不等于运动终止。
  - **双轨拓扑与时钟**：带标签链路由生成端发 `/cmd_vel_stamped` → `CmdVelMuxNode` 透传 `/muxed_cmd_vel_stamped` → `CmdVelSafetyGateNode`；保留无标签 `Twist` 与 `allow_untagged_twist=true` 默认兼容，遥控无标签 `Twist` 优先级最高，受管通道被旧 `epoch` 拦截时不得回落无标签导航 `Twist`；`clock_domain` 枚举区分 `MONOTONIC` / `ROS_SIM_TIME`，未知域、超龄、未来超容忍或时间回跳一律拒帧输出零速。
- **R2 · UNLOCKED（2026-12-06 审定）：锁存解除与监控有序换代。** 解锁 2.1 中 `HealthSpeedCap.msg`、4.3 健康接线、5.1/5.2 健康部分、6.1/6.2（已核实 `monitor_system` 主线 `9fcc3f78` 合入真实 320B `common/include/lm/lm_edge_telemetry_abi.h`，64B 对齐、`uint64_t ifname_words[2]`）及 8.1 对应接线验收。
  - **有序换代权威**：`SystemMonitorNode` 使用本机持久化单调递增 `monitor_generation`（每次启动原子 `+1` 并 `fsync`）配合同代严格递增 `msg_seq`；消费端仅接受 `generation` 严格前进的换代，旧代迟到帧一律丢弃，随机 ID 改变不作为接管证明；换代后保持原锁存上限不放宽。
  - **必需指标与恢复证据**：`runqlat_p99_us`、活跃网卡 RTT 与重传率均为必需指标；每次恢复窗口推进要求**所有必需指标**的 `sample_mono_ns` 均严格前进且处于正常区间（同一时间戳重复不推进窗口，禁止按轮询次数计数）；`HealthSpeedCap.msg` 携带逐项 `sample_mono_ns`，由消费端独立核验连续 `recover_windows`（默认 `5`）个不同新鲜正常窗口后方可解除锁存。
  - **双消费者一致与边界**：`CmdVelSafetyGateNode` 与 `MissionRunnerNode` 复用同一套锁存状态机（消息过期、监控退出或换代期间均维持保守限速与 `stop_new_dispatch=true`）；`stop_new_dispatch=true` 拦截新远程站点订单/批量/序列，放行已在途任务收尾与返航充电；未收到首包前默认正常放行（空路径配置完全旁路）；不提供绕过连续 5 窗的人工强解接口。
- **R3 · UNLOCKED（2026-12-06 审定）：重启后未对账路权的人工清场。** 解锁 3.2 人工清场尾项。
  - **服务接口**：现有 `/v2/preview_traffic_reservation_clear` 与 `/v2/clear_traffic_reservation_if_matches` 签名与旧行为冻结不变，持久化模式下仍整批拒绝未对账占用；在 `src/robot_interfaces_mission/srv/` 新增 `/v3/preview_traffic_reservation_clear`（`PreviewTrafficReservationClearV3.srv`）与 `/v3/clear_traffic_reservation_if_matches`（`ClearTrafficReservationIfMatchesV3.srv`）。
  - **核验与防重放**：按 owner 整组核验清场，绑定 `service_epoch`、`expected_owner_id`、`(expected_resource_ids, expected_resource_revisions)`、`expected_resume_robot_ids` 及审计原因字段；验收必须覆盖旧预览失效、同 owner 释放重获后旧预览失效、重启后重放失效。
  - **事务语义与边界**：核验通过后推进 `next_route_lock_revision`，移除对应 `unreconciled_resource_ids_`，在同一候选事务内执行清场 + 解冻 + 补授并先 `wal_->Update()` 落盘再提交内存与通知；写盘失败则锁存 fail-closed、不解冻不补授。本期 R3 仅覆盖运维现场核验后的人工清场，车辆重连自动对账另立后续变更。
  - **其余安全前置（保持不变）**：原子快照替换（非追加 WAL）；先完整持久化候选再提交内存并响应；任何写入失败封控且不把可能已替换的磁盘快照视作回滚。SAT 仅对经验证的非退化凸多边形与当前膨胀足迹使用；接触、过期/时钟未知位姿或不合法几何均不得证明清空，不声称验证轨迹扫掠。全退路预占须包含路径全部冲突边、节点和终点，不可部分提交。
- **R4 · UNLOCKED（2026-12-06 审定）：远端 `lm-cluster` 后端与本地并发载荷隔离。** 解锁 8.2 全量（含 `local-pool` 与远端 `lm-cluster`，已核实 `monitor_system` 主线 `9fcc3f78` 已审定 mTLS `Allocate`/`Submit`/`QueryAttempt` 合同）。
  - **本地并发载荷隔离**：为 `scripts/run_acceptance_baseline.sh` 增加显式隔离模式（如 `KEEP_ROS_DOMAIN_ID=1` 且仅按自身子进程组 `PGID` 清理、禁止全局 `pkill`），默认单跑行为保持不变。
  - **远端 `lm-cluster` 对接**：`scripts/cluster_sim_batch.py` 保持纯标准库，通过可配置的外部 mTLS 客户端命令调用 `monitor_system` 的 `Allocate`/`Submit`/`QueryAttempt`（Worker 自动注入 `ROS_DOMAIN_ID` 与 `LM_ATTEMPT_DIR`）；远端产物采用 `stdout_tail` 紧凑 JSON + SHA-256（或显式可配置的 `scp`/`rsync` 拉取）回传至本地单汇聚器根目录，校验完整后按既定协议排他创建相对符号链接 `COMMITTED` 并 `fsync` 父目录。
  - **远端宿主机硬规则**：独立容器/进程组隔离 + 独占 `ROS_DOMAIN_ID` + 复用 `~/.robot-nightly.lock`（`flock`），遇正式夜跑锁立即拒接返回可重试错误，绝不阻塞排队或抢锁；不假设共享盘，不自行新增常驻服务。

## Context

参见 `proposal.md`。`origin/main` 已合入 `2026-11-29-post-merge-hardening-and-split`（`7e2e9dc`），将 `mission_runner_node` 拆分为 1 个内部头与 5 个 `.cpp` 编译单元，同时仓库设有严格的 `check_robot_interfaces_split.sh`（锁死 `src/robot_interfaces/` 恰好 10 个文件）、`lint_interface_coverage.py`（双向校验字面量话题/服务与验收脚本）及 `tools/robot_guard.py verify-change`（校验 `git status` 全量变更路径均在 OpenSpec 文档中显式声明）。本设计遵循“纯函数内核 + 薄节点接线 + 默认向后兼容”原则，确保零发散收敛落地。

## Goals / Non-Goals

**Goals:**
- 在不破坏既有 110 项验收用例与接口兼容的前提下，补齐交管授予前目录同步落盘与离线封控、二维扫掠包络脱离判据及退避全路径原子预占；
- 实现独立于瞬态 BT 节点的 `ActionLifecycleManager`（解决末代 `halt` 迟到句柄取消盲区）与常驻异步 `StatefulActionNode` 编排器；
- 实现带 `motion_epoch` 的速度命令交接、只读消费 320 字节机载遥测共享页（校验 `sample_mono_ns` 年龄）与接收端锁存式（Latch）健康限速；
- 将 Qt 调度台高频位姿更新收敛为写时复制 `std::shared_ptr<const FleetPoseMap>` 原子指针交换，并提供按 `job_id` 唯一采纳产物的集群分片回归脚本。

**Non-Goals:**
- 不修改冻结的 `src/robot_interfaces/` 包，也不修改 `TrafficState.msg` 字段（保护控制台 JSON 编解码契约）；
- 不删除任何既有节点可执行目标（保留 `imu_filter_node`、`laser_filter_node`、`pure_pursuit_controller_node` 及 10 个既有 `Tick*BehaviorTree` 同步函数）；
- 不在 `colcon` 工作区内引入 `monitor_system` 源码编译依赖（跨系统仅通过固定 320 字节 C 头 `lm_edge_telemetry_abi.h` 与外部 CLI/gRPC 进程解耦交互）。

## Decisions

1. **前置分支对齐与独立 Worktree 约束**：
   - 实施前必须基于最新 `origin/main`（包含 `mission_runner_node.hpp` 6 文件拆分）在 `/Users/mima0000/CLionProjects/robot-worktrees/hardening-and-edge-linkage` 创建独立 worktree，绝不在旧单文件提交上直接修改。

2. **新增消息落入 `robot_interfaces_navigation` 并保持双轨兼容**：
   - 新增 `StampedMotionCommand.msg` 与 `HealthSpeedCap.msg` 归入 `src/robot_interfaces_navigation/`；
   - `CmdVelMuxNode` 与 `CmdVelSafetyGateNode` 同时保留原有 `/cmd_vel`、`/muxed_cmd_vel` 无标签 `Twist` 通道（兼容键盘遥控与既有 110 项验收），对受管导航通道启用 `motion_epoch` 与同源时钟年龄过滤；健康限速在 `CmdVelSafetyGateNode` 内采用锁存状态机，过期、退出或 `monitor_generation` 换代均保持已生效保守上限不自动放宽。

3. **交管持久化与几何校验均设计为纯组件可注入**：
   - `TrafficWalStore` 执行 `write(.new) → fsync(tmp_fd) → rename → fsync(dir_fd)` 四步断电安全协议；当 `traffic_persistence_dir` 为默认空串时不触碰磁盘，配置路径后在每次授予前强制落盘并在重启时递增 `service_epoch`、保留全部未对账离线车辆占区；旧 `/v2/preview_traffic_reservation_clear` 与 `/v2/clear_traffic_reservation_if_matches` 保持兼容，不用于解除持久化模式下的未对账封控（R3）；
   - 二维包络脱离采用分离轴定理（SAT）纯函数 `IsFootprintClearedFromConflictZone`，不引入重型第三方几何库。

**3.2 持久化首次启用与保守恢复（已确认）**：

- 仅在交管离线、确认现场无占用的首次部署，由操作者在全新的独占目录显式预置合法空快照；初始化期间须使用已有受控父目录及稳定路径；仅可信操作者和受信进程可修改相关目录项，禁止不受信进程或并行部署改名、替换或移除目标。初始化工具拒绝任何已存在目录，不能覆盖故障或历史快照。初始化继承逐级拒绝符号链接的路径约束，且同步新目录及父目录后才报告成功。运行服务绝不自动引导，更新不具备首次创建权限；启动或运行中下一次提交前发现快照缺失、格式/CRC 无效，或写入失败时，锁存停止发放新路权，不重新覆盖现场。默认空配置无磁盘访问，既有行为不变。
- 检查并持久化完整车辆路权候选后，再提交内存和响应/通知。覆盖直接申请、补授予、释放触发补授予、任务预占与入队失败回滚；回滚不能复用已分配的资源代次。旧人工封路记录不作为车辆租约落盘。失败不尝试把未知磁盘状态同步回旧状态。
- 恢复记录标为未对账；同车也不能将其当成可直接续授的路权。旧 `/v2` 清场先核对整个影响集合（包括同 owner 的其他锁及暂停组），命中未对账占用则整批拒绝，不释放、不解除暂停、不补授予。批量释放、任务清理也不能移除未对账占用；生产清理行为树不再旁路修改持久模式锁表，保持设施资源清理及旧纯函数契约。既有 `/v2` 接口签名保持不变；重启后未对账路权的运维现场核验清场按上文 **R3 · UNLOCKED** 通过新增 `/v3` 服务执行。
- 在 3.4 全退路预占未就绪前，只有当 `traffic_persistence_dir` 非空且处于 rolling 模式时，才抑制旧 `backoff` 决策：不撤销原等待，不发布退避指令，也不以 `pause` 替代本次退避。空配置、非 rolling 及原本选出的 `reroute`/`pause` 行为不变。3.2 的范围是交管路权签发与锁表事务，不扩展为全车运动指令门禁。

**3.4 rolling 退避预占（已确认）**：

- `TrafficService` 是提交权威。用同一回调内的规划快照计算退避，提交前复核实际参与规划和授予的状态（路权持有人、资源代次、封路、暂扣、等待及适用路网）；不得用 `service_epoch` 或单个资源代次代替全量版本验证。全路权候选包含退路上每条冲突边、每个站点及避让终点；无法表达或保护其中任一资源时不发 `backoff`。
- 先在候选状态中验证并准备全路径预占；版本变化、资源冲突或准备失败时不部分占用、不撤等待、不发指令。若启用 3.2 的持久化，先完成候选快照持久化，再提交权威锁表和退避路径记录；提交成功后才撤销让路车等待并发布现有 `TrafficYield.station_path`。普通申请与补授予读取同一锁表，不用旁路锁表；保持非 rolling、普通 `reroute` 和 `pause` 合同。
- 车端只执行已预占的原始有序路径；路径不适用时停等，不回退到自行重规划。逐段申请须识别本车预占并只交付当前段对应的租约；后程资源及避让终点不得因到站批量清理而提前释放。仅在有效租约和可信清空证据俱全时释放已通过资源；取消、改道或失联不自动释放无法证明清空的资源。旧请求、重发及重复释放不得影响当前路权。若现有接口不能可靠区分迟到指令或提供清空证据，线上启用保持阻塞；不要自行加协议或降低判据。

4. **Qt 位姿交换严守 C++17 标准语义**：
   - `RosBridge` 内部使用 `std::shared_ptr<const FleetPoseMap>` 配合 `std::atomic_load` / `std::atomic_store` 与单布尔脏标志 `pose_notify_pending_` 实现写时复制合并投递：先发布快照再 `exchange(true)`，由旧值 `false` 的生产者唤醒；GUI 先清标志再原子读取快照，避免 GUI 慢帧持业务互斥锁阻塞 `ros_executor` 线程（不在注释或文档中误称 C++17 `shared_ptr` 原子操作为硬件 lock-free）。

   - 定时帧可先于排队唤醒读取最新快照，但只有 GUI 已收到唤醒才在帧消费时清 pending，且清标志先于读取；Ops 与冒烟只读不清 pending。每次实际入站回调增加对应车辆计数，与本车完整位姿同一快照发布。
   - 实时地图通过 `DataSource` 的可选快照读取入口从现有帧刷新取最新完整位姿；合并唤醒只标记待刷新，实时位姿不再逐条排入 GUI 队列。回放继续使用 `poseReceived`，不改记录顺序。
   - 冒烟统计从实时数据源按车读取入站里程计累计计数并取测量窗口增量，不以合并唤醒或 GUI 帧率代替输入频率；Ops 验收读取同一最新快照的 `vx`、`wz`、`stamp`，不放宽断言。低频快照、事务和事件继续走原有排队通道。

5. **受控变更文件全量仓库相对路径清单（锚定 `robot_guard.py verify-change`）**：
   - 领域接口包：
     - `src/robot_interfaces_navigation/msg/StampedMotionCommand.msg`
     - `src/robot_interfaces_navigation/msg/HealthSpeedCap.msg`
     - `src/robot_interfaces_navigation/CMakeLists.txt`
     - `src/robot_interfaces_mission/srv/PreviewTrafficReservationClearV3.srv`
     - `src/robot_interfaces_mission/srv/ClearTrafficReservationIfMatchesV3.srv`
     - `src/robot_interfaces_mission/CMakeLists.txt`
   - 任务与交管核心（`robot_tasks`）：
     - `src/robot_tasks/include/robot_tasks/traffic_wal_store.hpp`
     - `src/robot_tasks/src/traffic_wal_store.cpp`
     - `src/robot_tasks/test/traffic_wal_store_test.cpp`
     - `src/robot_tasks/src/initialize_traffic_snapshot.cpp`（3.2 离线首次初始化工具）
     - `src/robot_tasks/include/robot_tasks/swept_envelope.hpp`
     - `src/robot_tasks/src/swept_envelope.cpp`
     - `src/robot_tasks/test/swept_envelope_test.cpp`
     - `src/robot_tasks/include/robot_tasks/action_lifecycle_manager.hpp`
     - `src/robot_tasks/src/action_lifecycle_manager.cpp`
     - `src/robot_tasks/test/action_lifecycle_manager_test.cpp`
     - `src/robot_tasks/include/robot_tasks/async_mission_bt_executor.hpp`
     - `src/robot_tasks/src/async_mission_bt_executor.cpp`
     - `src/robot_tasks/test/async_mission_bt_executor_test.cpp`
     - `src/robot_tasks/include/robot_tasks/mission_context.hpp`
     - `src/robot_tasks/include/robot_tasks/traffic_reservation.hpp`
     - `src/robot_tasks/src/traffic_reservation.cpp`
     - `src/robot_tasks/test/traffic_reservation_test.cpp`
     - `src/robot_tasks/include/robot_tasks/traffic_deadlock.hpp`
     - `src/robot_tasks/src/traffic_deadlock.cpp`
     - `src/robot_tasks/test/traffic_deadlock_test.cpp`
     - `src/robot_simulation/src/fleet_robot_agent_node.cpp`（3.4 按预占路径执行和释放）
     - `src/robot_tasks/include/robot_tasks/traffic_service.hpp`
     - `src/robot_tasks/src/traffic_service.cpp`
     - `src/robot_tasks/test/traffic_clear_service_test.cpp`
     - `src/robot_tasks/src/mission_runner_node.hpp`
     - `src/robot_tasks/src/mission_runner_node.cpp`
     - `src/robot_tasks/src/mission_runner_fleet.cpp`
     - `src/robot_tasks/src/mission_runner_station_orders.cpp`（3.2 持久化预占失败补偿）
     - `src/robot_tasks/src/mission_runner_facility_scenario.cpp`（3.2 任务清理不旁路修改持久锁）
     - `src/robot_tasks/src/mission_runner_restart.cpp`
     - `src/robot_tasks/src/navigate_sequence_server_node.cpp`
     - `src/robot_tasks/include/robot_tasks/motion_epoch_sync.hpp`
     - `src/robot_tasks/CMakeLists.txt`
     - `src/robot_tasks/package.xml`
   - 速度多路复用、路径跟踪与安全门控（`robot_teleop` / `robot_path_tracking` / `robot_bringup`）：
     - `src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp`
     - `src/robot_teleop/src/cmd_vel_mux_node.cpp`
     - `src/robot_teleop/src/cmd_vel_safety_gate_node.cpp`
     - `src/robot_teleop/launch/cmd_vel_stack.launch.py`
     - `src/robot_teleop/test/cmd_vel_safety_test.cpp`
     - `src/robot_teleop/CMakeLists.txt`
     - `src/robot_teleop/package.xml`
     - `src/robot_path_tracking/src/pure_pursuit_controller_node.cpp`
     - `src/robot_path_tracking/CMakeLists.txt`
     - `src/robot_path_tracking/package.xml`
     - `src/robot_bringup/launch/tracking.launch.py`
   - 机载遥测读取与健康监控（`robot_utils`）：
     - `src/robot_utils/include/robot_utils/lm_edge_telemetry_abi.h`
     - `src/robot_utils/include/robot_utils/edge_telemetry_reader.hpp`
     - `src/robot_utils/src/system_monitor_node.cpp`
     - `src/robot_utils/test/edge_telemetry_monitor_test.cpp`
     - `src/robot_utils/CMakeLists.txt`
     - `src/robot_utils/package.xml`
   - Qt 6 调度台连接层（`robot_console`）：
     - `src/robot_console/include/robot_console/ros_bridge.hpp`
     - `src/robot_console/src/ros_bridge.cpp`
     - `src/robot_console/test/pose_snapshot_exchange_test.cpp`
     - `src/robot_console/CMakeLists.txt`
     - `src/robot_console/test/console_ops_acceptance.cpp`
     - `src/robot_console_core/include/robot_console_core/data_source.hpp`
     - `src/robot_console_core/include/robot_console_core/map_scene.hpp`
     - `src/robot_console_core/include/robot_console_core/smoke_run.hpp`
     - `src/robot_console_core/src/main_window.cpp`
     - `src/robot_console_core/src/map_scene.cpp`
     - `src/robot_console_core/src/smoke_run.cpp`
     - `src/robot_console_core/include/robot_console_core/smoke_metrics.hpp`
     - `src/robot_console_core/src/smoke_metrics.cpp`
   - 验收门禁、分片批处理工具与基线表：
     - `docs/baseline/interface_coverage.tsv`
     - `scripts/acceptance_cases.tsv`
     - `scripts/check_motion_epoch_and_health_latch.sh`
     - `scripts/check_navigate_sequence_cancel.sh`
     - `scripts/check_scenario_workflow_shapes.sh`（常驻 `rclpy` 消除短命 CLI 服务应答反向匹配超时）
     - `scripts/robot_wait.sh`（`wait_service_type` / `wait_topic_type` 单次探测超时与 `--no-daemon` 兜底）
     - `scripts/run_console_ops.sh`（跨 `ROS_DOMAIN_ID` 清理与预热 `ros2cli.daemon`）
     - `scripts/run_acceptance_baseline.sh`
     - `scripts/cluster_sim_batch.py`
     - `scripts/test_cluster_sim_batch.py`

## Risks / Trade-offs

- **[Risk] 新增发布话题触发 `lint_interface_coverage.py` 或 `RosBridge` 零业务发布审计失败** → **Mitigation**：`RosBridge` 严禁创建任何 publisher；所有节点新增字面量话题同步写入 `docs/baseline/interface_coverage.tsv`、`scripts/acceptance_cases.tsv` 与 `scripts/check_motion_epoch_and_health_latch.sh`。
- **[Trade-off] 授予前持久化可能增加尾延迟**：记录启用与关闭持久化时的授予延迟及吞吐；纯内存测试默认不开启磁盘目录。
