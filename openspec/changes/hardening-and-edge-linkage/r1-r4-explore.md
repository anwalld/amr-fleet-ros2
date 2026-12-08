# R1–R4 施工门槛探索：所有不明确点与待决策清单

> **状态**：**已定稿并吸收进 `design.md`、相关 `specs/` 与 `tasks.md`（2026-12-06 15:29 北京时间，用户已逐项选定并授权写入与 `/opsx:verify`）**。  
> **基准工作树**：`/Users/mima0000/CLionProjects/robot-worktrees/hardening-and-edge-linkage`（分支 `hardening-and-edge-linkage`，HEAD `7e2e9dc9c1e72a16ab87165e53d4224dd2f4a31b`）。

---

## 一、R1 · 运动代次生产与交接

**受阻塞任务**：`2.1`（`StampedMotionCommand.msg`）、`4.3`（运动代次接线部分）、`5.1`、`5.2`、`8.1`（运动部分）。  
**已有硬约束**：禁止在转发端用当前 `motion_epoch` 重标原始 `Twist`；保留旧无标签 `Twist` 通道与 `allow_untagged_twist=true` 默认兼容；Action 取消受理不等于运动终止；不修改冻结的 `src/robot_interfaces/`（10 文件）。

### 不明确点清单

- **R1-Q1｜真实速度生成端的纳入范围**
  - **代码现状**：仓库内发布速度的节点不止 `pure_pursuit_controller_node`（`/tracking_cmd_vel`），还包括：
    1. `stanley_controller_node`（`/tracking_cmd_vel`）
    2. Nav2 控制器（`/nav2_cmd_vel`，外部标准包，原生不发 `StampedMotionCommand`）
    3. `navigate_sequence_server_node`（参数 `simulated_cmd_vel_topic`，默认 `/virtual_rc/cmd_vel`）
    4. 遥控链路 `keyboard_teleop_node` / `virtual_rc_node`（`/teleop_cmd_vel`）
  - **不明确点**：
    1. 本期受管带代次生成端是否**仅限 `pure_pursuit_controller_node`**，还是同步包含 `stanley_controller_node` 与 `navigate_sequence_server_node` 仿真速度路径？
    2. 对原生只发 `Twist` 的 **Nav2**，因为禁止转发端重标 `Twist`，在启用 `allow_untagged_twist=false` 时 Nav2 是否允许运行，还是直接被门控拒收（即带代次门控仅覆盖自研跟踪器）？

- **R1-Q2｜`motion_epoch` 的唯一权威与分发链路**
  - **不明确点**：
    1. 谁是 `motion_epoch` 的唯一权威生产/递增者？（候选：`MissionRunnerNode` / `NavigateSequenceServerNode` / `CmdVelSafetyGateNode`）
    2. 新 `motion_epoch` 如何同步给**速度生成端**（如 `pure_pursuit_controller_node`）和**安全门控端**（`CmdVelSafetyGateNode`）？
       - 通过新增话题（需同步登记 `interface_coverage.tsv`）？
       - 通过 Action Goal 字段（涉及 `robot_interfaces_navigation` 或现有 Action 接口变更）？
       - 通过同步服务调用（门控端先确认新代次生效，生成端再开闸）？
    3. 如果生成端与门控端通过异步话题各自接收新代次，在门控端尚未收到新 `epoch` 前生成端已发出新代次帧，是直接丢弃等门控跟上，还是要求门控先 ack？

- **R1-Q3｜`motion_epoch` 递增/失效的完整状态机**
  - **不明确点**：
    1. 启动初始 `motion_epoch` 是 `0`（视为永无效，必须显式激活到 `>= 1`）还是 `1`？重启后是否要求比上次大（是否持久化，还是只保单进程单调）？
    2. 下列事件哪些必须递增/失效当前 `motion_epoch`：
       - 新目标启动、目标抢占、任务暂停（`SetSequencePause`）、取消请求发出（`halt` / `cancel_requested`）、取消被拒或超时未决、手动接管（`/manual_takeover/state`）、急停（`/enable_emergency_stop`）？
    3. 暂停恢复（resume）或手动接管/急停解除后，是复用旧 `epoch` 还是必须分配新 `epoch`？
    4. 取消已受理但尚未收到终态回调（或取消被拒）期间，门控端是否立即失效旧 `epoch` 并强制输出零速？

- **R1-Q4｜`CmdVelMuxNode`、`twist_mux` 与 `CmdVelSafetyGateNode` 的拓扑和双轨仲裁**
  - **代码现状**：
    - `CmdVelMuxNode` 与 `CmdVelSafetyGateNode` 当前都直接发布 `/cmd_vel`；
    - 现有安全门控默认订阅 `input_topic=/muxed_cmd_vel`（上游往往是外部 `twist_mux`，而标准 `twist_mux` 只支持 `geometry_msgs/Twist`，无法透传 `StampedMotionCommand`）。
  - **不明确点**：
    1. 实际运行时 `/cmd_vel_stamped -> /muxed_cmd_vel_stamped` 谁是上游、谁是下游？`CmdVelMuxNode` 发布 `/muxed_cmd_vel_stamped` 给 `CmdVelSafetyGateNode` 吗？那使用外部 `twist_mux` 的 launch 配置怎么走？
    2. 当 `allow_untagged_twist=true`（默认兼容）且同时存在无标签 `Twist`（如遥控）与带标签 `StampedMotionCommand`（如跟踪）时，仲裁优先级怎么定？（例如：遥控无标签 `Twist` 是否永远高于受管带标签通道？当受管带标签通道被旧 `epoch` 拦截时，是否允许回落到无标签 `Twist`？）

- **R1-Q5｜时钟域、最大年龄与跳时规则**
  - **不明确点**：
    1. `clock_domain` 字段的具体枚举取值是什么？（例如 `0=UNKNOWN, 1=MONOTONIC, 2=ROS_SIM_TIME`，未知域一律拒绝？）
    2. 速度帧的最大允许年龄（`max_age_ms`）和未来时间戳容忍度（`max_future_skew_ms`）默认值各是多少？
    3. 仿真回放或 `use_sim_time` 发生时间回跳（`now < last_stamp`）时，是判定为旧帧丢弃、触发停机锁存，还是允许在递增 `motion_epoch` 后复位？

- **R1-Q6｜`StampedMotionCommand.msg` 精确字段契约**
  - **不明确点**：需最终锁定字段名、类型与常量定义，例如：
    - `uint64 motion_epoch`、`int64 stamp_ns`、`uint8 clock_domain`（及常量）、`string source_id`、`geometry_msgs/Twist twist` 是否足够，是否还需要 `uint64 seq` 或 `uint32 ttl_ms`？

---

## 二、R2 · 锁存解除与监控有序换代

**受阻塞任务**：`2.1`（`HealthSpeedCap.msg`）、`4.3`（订阅 `/system_health/speed_cap`）、`5.1`（健康锁存纯函数）、`5.2`（门控订阅）、`6.1`（等真实 ABI）、`6.2`、`8.1`（健康部分）。  
**已有硬约束**：缺失/过期/监控退出/换代均不自动放宽锁存上限；随机 ID 改变不是接管证明；同一指标时间戳重复不推进窗口；恢复要求**所有必需指标**都推进到新鲜正常样本，不能按轮询次数计算。

### 不明确点清单

- **R2-Q1｜跨仓依赖 `lm_edge_telemetry_abi.h`（320 字节）的权威来源**
  - **代码现状**：本机 `monitor_system` 尚无 `common/include/lm/lm_edge_telemetry_abi.h` 文件，按规则严禁在 `robot` 仓自造 ABI。
  - **不明确点**：
    1. 是先在 `monitor_system` 定稿并落盘 320 字节 `lm_edge_telemetry_abi.h`，再解锁 `6.1`/`6.2`；
    2. 还是先在 `robot` 侧把 `HealthSpeedCap.msg` + 锁存/换代纯函数（R2 协议）定稿，将 `6.1` 继续留到跨仓 ABI 落盘后再做？

- **R2-Q2｜监控实例换代的“有序接管权威”如何证明**
  - **硬约束**：“随机 ID 改变不是接管证明”，且必须覆盖旧发布者迟到帧。
  - **不明确点**：新启动的 `SystemMonitorNode` 如何向消费端（`CmdVelSafetyGateNode`、`MissionRunnerNode`）证明自己是合法的新一代实例，而不是被网络延迟送达的旧实例？
    - **方案 A**：在共享页或本机状态文件维护严格单调递增的持久化 `monitor_generation`（每次启动原子 `+1` 并 `fsync`），消费端只接受 `generation > active_generation` 的换代（同代按 `msg_seq` 严格递增），旧代包一律丢弃。
    - **方案 B**：单调启动时间戳 `instance_boot_mono_ns`（同机重启内严格递增）+ `monitor_instance_id`；但宿主机整机重启后单调时钟归零（整机重启时消费端也会重启，风险低，需确认是否足够）。
    - **方案 C**：外部守护/协调者下发代次令牌。
  - **补充问题**：换代被确认后，旧锁存上限依然**不立即放宽**，新实例必须完整走完连续 `recover_windows=5` 个新鲜正常采样窗口后才能解除锁存——这一点是否确认？

- **R2-Q3｜“必需指标集合”与“重复时间戳不推进窗口”的精确定义**
  - **不明确点**：
    1. 哪些指标属于**必需指标**？（目前提案/规格提到 `runqlat_p99_us`、活跃网卡 RTT、活跃网卡重传率——三者都是必需项吗？对应告警阈值与恢复滞回阈值分别是多少，是否独立可配？）
    2. 如果某台机器/环境只采到了调度延迟、活跃网卡未配置或某项指标无样本，是视为“必需指标缺失 → 保持保守限速/不可恢复”，还是允许配置可选项？
    3. 窗口推进规则：
       - 是要求**每一次计数递增，所有必需指标的 `sample_mono_ns` 都必须严格前进**（联合新窗口），还是按指标分别计满 5 个新样本且最后同时处于正常区间？
    4. **由谁计数 `recover_windows=5`**：
       - 仅 `SystemMonitorNode` 内部计数并在达标后发 `recovery_confirmed=true`（但消费端如何防止单包伪造或换代首包误解除）？
       - 还是 `HealthSpeedCap.msg` 携带本次新鲜样本的时间戳/恢复窗口计数（或由消费端校验每个窗口对应的 `sample_mono_ns` 确实推进了 5 次）？

- **R2-Q4｜两个消费者（`CmdVelSafetyGateNode` 与 `MissionRunnerNode`）的一致性契约**
  - **不明确点**：
    1. 降级时的保守速度上限默认是多少（线速度 `m/s`、角速度 `rad/s`），由谁配置（`SystemMonitorNode` 下发，还是消费端本地兜底值与消息取 `min`）？
    2. `MissionRunnerNode` 消费 `stop_new_dispatch` 时，是否使用**与 `CmdVelSafetyGateNode` 完全相同的锁存状态机**（即消息过期、监控退出、监控换代期间，同样保持 `stop_new_dispatch=true` 不自动恢复接单，直到连续 5 窗新鲜正常恢复）？
    3. `stop_new_dispatch=true` 具体拦截哪些入口、放行哪些入口？
       - 拦截：远程新站点运输订单、批量订单、序列任务？
       - 放行：已在途任务收尾、紧急返航/充电对接、人工清场/暂停/取消？
    4. 若 `CmdVelSafetyGateNode` 和 `MissionRunnerNode` 因启动顺序不同导致一个收到过降级包、一个未收到，是否接受瞬时不一致（依赖周期重发 + `transient_local` QoS 收敛），还是需要额外的状态同步？

- **R2-Q5｜初始启动态与人工干预边界**
  - **不明确点**：
    1. 启用健康监控后，消费端刚启动且**尚未收到任何 `/system_health/speed_cap`** 时：默认按正常放行（直到收到首包或超时），还是启动即保守限速直到收到健康证据？
    2. 进入锁存限速后，除了等待连续 5 个新鲜正常采样窗口自动解除外，是否允许/需要提供运维人工重置接口？

- **R2-Q6｜`HealthSpeedCap.msg` 精确字段契约**
  - **不明确点**：除已有草案字段（`monitor_instance_id`、`msg_seq`、`valid_until_mono_ns`、线/角速度上限、`stop_new_dispatch`、`telemetry_stale`）外，按 R2-Q2/Q3 需要补充哪些字段？（例如 `monitor_generation`、`sched_sample_mono_ns`、`net_sample_mono_ns`、`healthy_window_count`、`recover_windows_required`、`reason`）。

---

## 三、R3 · 重启后未对账路权的人工清场

**受阻塞任务**：`3.2` 尾项（当前 3.2A/3.2B/3.2C 已全部完成并通过独立复核，仅差 R3 解锁）。  
**已有硬约束**：现有 `/v2/preview_traffic_reservation_clear` 与 `/v2/clear_traffic_reservation_if_matches` 服务签名与旧行为**冻结不改**；持久化模式下任何旧 `/v2` 清场都不能解除未对账占用；解锁须提交绑定 `service_epoch` 与当前资源代次的协议，并通过“旧预览失效”“同 owner 重获后失效”“重启后重放失效”用例。

### 不明确点清单

- **R3-Q1｜新协议的服务名与接口包归属**
  - **不明确点**：
    1. 新增接口落入 `src/robot_interfaces_mission/srv/`（不触碰冻结的 `robot_interfaces` 10 文件），具体服务名与数量怎么定？
       - **方案 A**：新增一对服务 `/v3/preview_traffic_reservation_clear` + `/v3/clear_traffic_reservation_if_matches`（预览返回 `service_epoch`、`resource_ids`、`resource_revisions`、`unreconciled_resource_ids`、`resume_robot_ids`；清场校验全部字段严格匹配）。
       - **方案 B**：仅新增一个专用对账/核验清场服务 `/v2/reconcile_clear_traffic_reservation`（或 `/v2/clear_unreconciled_traffic_reservation`），但仍需决定操作者从哪里读取当前 `service_epoch` 和每个资源的 `revision`（例如新增 `/v2/inspect_traffic_reservations` 只读查询服务，因为 `ListTrafficReservations` 与 `TrafficState.msg` 均冻结不能改字段）。

- **R3-Q2｜清场粒度与校验绑定字段**
  - **不明确点**：
    1. 人工核验清场是**按 owner 整组核验清场**（和条件清场一致，避免把同一辆车拆得只剩半截锁），还是允许**单资源精准销账**？
    2. 请求里必须绑定哪些校验字段？
       - `expected_service_epoch`（防重启重放）
       - `expected_owner_id`
       - `expected_resource_ids` + `expected_resource_revisions`（一一对应，防同 owner 释放重获后旧预览复用）
       - `expected_resume_robot_ids`（防暂停组变化）
       - 是否还需要 `operator_id` / `verification_reason` 审计字段记录到日志？

- **R3-Q3｜清场成功后的代次推进、持久化与补授语义**
  - **不明确点**：
    1. 清除未对账占用后，是否将 `next_route_lock_revision` 推进（单调 `+1`），并从 `unreconciled_resource_ids_` 中移除对应资源？
    2. 清除后是否在**同一候选事务**内触发 `GrantWaiters` 补授并先 `wal_->Update()` 落盘再提交内存与对外通知（与 3.2C 现有条件清场一致），还是人工清场只删锁、由下一次申请/1Hz 定时器再补授？
    3. 若持久化写盘失败，是否同样锁存 fail-closed 且不解冻、不补授、返回 `ERROR`？

- **R3-Q4｜与“车辆重连自动对账”的边界**
  - **不明确点**：
    - 本期 R3 解锁是否**仅覆盖运维现场核验后的人工清场**，而“在线车辆上报位姿/租约令牌自动对账销账”留作后续独立变更？还是需要本期一并定义？

---

## 四、R4 · 远端 `lm-cluster` 后端（及 8.2 本地载荷隔离）

**受阻塞任务**：`8.2`（远端后端阻塞；本地原子提交内核已通过独立审计，但真实并发载荷隔离仍待定）。  
**已有硬约束**：单汇聚器根目录内先校验并持久化完整不可变 attempt 产物，再排他创建相对符号链接 `COMMITTED` 并 `fsync` 父目录；不假设共享盘；不自行新增常驻服务；不破坏现有 `run_acceptance_baseline.sh`。

### 不明确点清单

- **R4-Q1｜本地 `local-pool` 真实并发载荷如何隔离（解开 8.2 本地部分）**
  - **代码现状**：`scripts/run_acceptance_baseline.sh` 目前会：
    - 随机覆盖 `ROS_DOMAIN_ID`（第 196 行：`RANDOM % 150 + 50`）；
    - 执行全局 `pkill -KILL`（第 99–104 行）杀光本机所有 ROS/Gazebo/Python 进程。
    因此绝不能直接作为 `local-pool` 并发分片载荷。
  - **不明确点**：本地 `local-pool` 的真实并发载荷选哪条路？
    - **方案 A**：给 `run_acceptance_baseline.sh` 增加显式受控隔离模式（如 `KEEP_ROS_DOMAIN_ID=1` + 仅按子进程组 `PGID` 清理而不全局 `pkill`）。
    - **方案 B**：`local-pool` 默认只跑独立无头单测/轻量仿真命令，不动 `run_acceptance_baseline.sh`。

- **R4-Q2｜与 `monitor_system` 的票据申请/续期/释放合同**
  - **不明确点**：
    1. 调用 `monitor_system` 申请算力票据的具体入口是什么？（外部 CLI 命令名、参数、stdout JSON 格式、失败退出码）
    2. 票据包含哪些字段？（例如 `ticket_id`、`worker_host`、`assigned_domain_id`、`lease_ttl_s`、`token`）
    3. 长时间分片执行期间，如何续期（heartbeat）？票据过期或被抢占时 worker 如何中止且不污染汇聚目录？

- **R4-Q3｜远端结果回传与完整性校验协议（无共享盘）**
  - **不明确点**：
    1. 远端 worker 执行完后，产物通过什么方式传回本地单汇聚器？（`scp`/`rsync` over SSH、对象存储/HTTP、还是 `monitor_system` CLI 代理拉取？）
    2. 汇聚器接收后依据什么校验完整性？（例如 `summary.json` Schema + 随包 `manifest.sha256` 校验和？）
    3. 网络中断时的断点/重传是否按新的 `attempt_id` 重试，确保已发布 `COMMITTED` 指向的 attempt 目录永不被覆盖或就地修改？

- **R4-Q4｜远端宿主机资源与进程隔离规则**
  - **不明确点**：
    1. 同一远端宿主机跑多个并发分片时，如何保证 `ROS_DOMAIN_ID` 独占、Gazebo/FastDDS 端口不冲突、且每个分片清理时只杀自己的进程组/容器而不误杀同机其他分片？
    2. 是否要求远端分片强制跑在独立容器（如 Docker `--network none` 或独立网络命名空间）内？

- **R4-Q5｜远端宿主机夜跑锁互斥规则**
  - **不明确点**：
    1. 远端宿主机是否同样以 `~/.robot-nightly.lock`（`flock`）作为正式夜跑互斥锁？
    2. 远端分片检测到正式夜跑锁被持有时，策略是**立即拒接返回可重试错误（让调度器改派其他节点）**，还是**阻塞排队等待锁释放**？

---

## 五、建议决策顺序（供参考）

1. **最先解 R3**（共 4 个问题 `R3-Q1`~`R3-Q4`）：范围最收敛、无外部跨仓依赖；定稿后可直接闭环 **3.2** 并勾选。
2. **其次解 R1 与 R2**（可同步定稿 `2.1` 的两个 `.msg`）：
   - 先拍板 `R1-Q1/Q2/Q4`（哪些生成端纳入、谁是 `epoch` 权威、与 `twist_mux` 的拓扑关系）和 `R2-Q1/Q2/Q3/Q4`（ABI 依赖顺序、实例换代证明方式、必需指标与两消费者一致策略）。
3. **最后解 R4**（含 `R4-Q1` 本地载荷隔离）：如短期不急着接远端集群，可先仅拍板 `R4-Q1` 完成 8.2 本地闭环，远端 `R4-Q2`~`R4-Q5` 等 `monitor_system` 票据合同落定后再解锁。
