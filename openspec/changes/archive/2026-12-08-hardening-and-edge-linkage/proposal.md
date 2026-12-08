# Proposal

## 交付范围与施工门槛

`design.md` 的 R1–R4 为强制前置门槛。阻塞项仅保留设计意图，不得实施、配置启用或计为交付；不允许接手者自行选协议或引入外部依赖。

## Why

当前系统已完成 M0–M4 多车滚动路权、死锁检测与任务控制主线，但在断电重启安全边界、窄道几何清空、异步导航末代取消时序、同源残余速度帧拦截以及同机实时健康降级联动上仍需收敛加固：（1）`TrafficService` 签发路权前尚未执行含父目录 `fsync` 的断电安全持久化，弯道/叉口释放仅按站点事件而未校验完整二维车体扫掠包络脱离，且退避路径未对途经冲突区做全退路原子预占；（2）行为树子树 `halt()` 在末代目标 `GoalHandle` 尚未返回且无后续新目标时存在迟到句柄取消盲区，且无状态 `Twist` 多路复用无法识别切换后滞留队列的同源旧代次速度帧；（3）车端缺少消费机载只读遥测共享页（校验样本年龄）并在监控异常退出/换代期间保持锁存（Latch）保守限速的闭环，同时需补齐 Qt 调度台位姿写时复制快照交换与无头压测集群分片唯一采纳工具。

## What Changes

- **新增导航、健康限速与 `/v3` 清场领域接口（严格落入 `src/robot_interfaces_navigation/` 与 `src/robot_interfaces_mission/`，保持旧 `src/robot_interfaces/` 10 文件冻结不变）**：
  - 新增 `src/robot_interfaces_navigation/msg/StampedMotionCommand.msg`（携带 `motion_epoch`、`stamp_ns`、`clock_domain`、`source_id`、`twist`）与 `src/robot_interfaces_navigation/msg/HealthSpeedCap.msg`（携带持久化单调递增 `monitor_generation`、观测用 `monitor_instance_id`、`msg_seq`、`valid_until_mono_ns`、逐项 `runq_sample_mono_ns` / 活跃网卡 `sample_mono_ns`、限速上限、`stop_new_dispatch`、`telemetry_stale`）；
  - 新增 `src/robot_interfaces_mission/srv/PreviewTrafficReservationClearV3.srv` 与 `ClearTrafficReservationIfMatchesV3.srv`（绑定 `service_epoch` 与资源代次，保留既有 `/v2` 不变）。
- **交管授予前目录级持久化、离线占区封控与二维包络/全退路预占（`src/robot_tasks/`）**：
  - 新增 `traffic_wal_store.{hpp,cpp}` 实现签发 `grant` 前的临时文件 `fsync` + `rename` + 父目录 `fsync`，重启递增持久化 `service_epoch` 并对未完成对账的占区车辆（含离线车辆）持续保持封控；既有 `/v2/clear_traffic_reservation_if_matches` 不得解除未对账占用，运维现场核验清场通过新增 `/v3` 服务绑定 `service_epoch` 与资源代次执行；
  - 新增 `swept_envelope.{hpp,cpp}` 校验弯道/交叉口含外摆与后悬的二维车体包络脱离冲突多边形；rolling 死锁退避由 `TrafficService` 在发令前复核并原子预占整条退路，车端只执行已预占的路径，不能证明已清空的资源不释放。
- **常驻异步行为树执行器与长寿命请求表末代取消补偿（`src/robot_tasks/`）**：
  - 新增 `action_lifecycle_manager.{hpp,cpp}`（逐槽维护 `goal_token` 与显式 `revoke_requested` 标记，覆盖无后继目标的末代 `halt` 迟到句柄自动补发取消）与基于 `BT::StatefulActionNode` + `BT::ReactiveSequence` 的常驻异步树执行器 `async_mission_bt_executor.{hpp,cpp}`，保留全部既有 `Tick*BehaviorTree` 纯函数兼容。
- **带代次速度交接与机载遥测锁存式（Latch）健康限速（`src/robot_teleop/`、`src/robot_path_tracking/`、`src/robot_utils/`）**：
  - 在 `cmd_vel_safety.hpp` 扩展 `motion_epoch` 与同源时钟年龄核验，以及过期/退出/实例换代均不自动放宽的锁存式健康限速纯函数；
  - 在 `src/robot_utils/` 放入与 `monitor_system` 字节级一致的 320 字节 `lm_edge_telemetry_abi.h` 与只读 `edge_telemetry_reader.hpp`，由 `SystemMonitorNode` 核验逐项 `sample_mono_ns` 年龄后发布 `/system_health/speed_cap`。
- **Qt 6 调度台位姿写时复制快照交换与无头回归分片提交工具（`src/robot_console/`、`scripts/`）**：
  - `RosBridge` 高频位姿通道改为写时复制 `std::shared_ptr<const FleetPoseMap>` 原子指针交换（消除 GUI 慢帧持互斥锁阻塞 Executor 与信号队列积压），保持有序事务通道分离；
  - 新增 `scripts/cluster_sim_batch.py` 分配独立 `ROS_DOMAIN_ID` 与 `attempt` 目录并按 `job_id` 条件原子提交唯一采纳有效回归产物。

## Capabilities

### New Capabilities
- `edge-health-degradation`: 车端通过只读共享内存页消费本机调度延迟与活跃网卡遥测、校验样本年龄，并向速度安全门控与任务中枢输出锁存式（Latch）保守限速及停接新单控制信号。

### Modified Capabilities
- `route-reservation`: 增加授予前含父目录同步的持久化与离线占区持续封控、弯道/叉口二维车体扫掠包络脱离判据以及死锁退避全程冲突区原子预占要求。
- `mission-control`: 增加常驻异步行为树末代 `halt` 迟到句柄取消补偿（`revoke_requested`）以及生成端绑定 `motion_epoch` 的带代次速度命令交接要求。
- `operator-console`: 将高频车辆位姿跨线程传递收敛为写时复制不可变快照原子指针交换，与有序状态/事件通道分离。
- `acceptance-validation`: 新增接口覆盖登记、运动代次与健康限速锁存验收用例，以及隔离 `ROS_DOMAIN_ID` 分片批处理按 `job_id` 唯一采纳产物的验证要求。

## Impact

- **受影响包与脚本**：`src/robot_interfaces_navigation`、`src/robot_interfaces_mission`、`src/robot_tasks`、`src/robot_simulation`、`src/robot_teleop`、`src/robot_path_tracking`、`src/robot_utils`、`src/robot_console`、`src/robot_console_core`、`scripts/`、`docs/baseline/interface_coverage.tsv`。
- **兼容性**：严守旧 `src/robot_interfaces/` 10 文件冻结红线；不改动 `TrafficState.msg` 与既有 `/v2/*` 服务签名；未配置 `traffic_persistence_dir` 或 `edge_telemetry_shm_path` 时默认回退无外部文件依赖模式，兼容现有全部 724+ 单测与 110 项验收用例。
