# Spec Delta

## ADDED Requirements

### Requirement: 末代异步动作撤销意图登记与迟到句柄补发取消
长寿命异步动作请求管理组件 SHALL 为每个动作槽维护单调递增 `goal_token` 与显式布尔撤销标志 `revoke_requested`。当上层行为树节点被 `halt` 或任务取消且后续不再发起新目标时，系统 MUST 立即将该槽非终态条目的 `revoke_requested` 置为真并使旧运动代次失效；若服务端目标受理句柄在此后才异步返回，系统 MUST 因检测到 `revoke_requested` 为真而立即自动对该迟到句柄补发取消请求，若取消被拒或超时未决则保持零速受控停等。

**实施范围：** R1 已于 2026-12-06 审定解锁：本期带代次速度生成端为 `pure_pursuit_controller_node`，`MissionRunnerNode`/`NavigateSequenceServerNode` 为 `motion_epoch` 唯一权威（初始 0 无效，激活 >=1），经确定性通道先通告 `CmdVelSafetyGateNode` 再开闸；严禁转发端重标原始 `Twist`。

#### Scenario: 行为树末代 halt 后迟到返回 GoalHandle
- **WHEN** 导航动作已异步发出但句柄尚未返回，此时触发 `halt` 终止任务且不再派发任何后续目标，随后服务端返回已受理的目标句柄
- **THEN** 请求管理组件立即对该迟到句柄自动发出 `async_cancel_goal`，且旧目标后续反馈与终态回调不会污染当前空闲/停等状态

### Requirement: 生成端绑定运动代次的速度命令交接
受管导航与路径跟踪速度生成端在发起新运动目标时 SHALL 绑定当前活跃单调递增 `motion_epoch` 与统一时钟域生成时间戳 `stamp_ns`（实机与无头模式使用单调时钟，仿真时钟模式使用 ROS 时钟）随带标签速度消息经多路复用透传至速度安全门控。发生抢占、暂停或取消切换时，安全门控 MUST 立即失效旧 `motion_epoch` 并输出零速；新目标开闸后 MUST 丢弃所有 `motion_epoch` 不等于当前活跃代次或时钟年龄越界的速度帧。

#### Scenario: 切换新目标后队列滞留的同源旧代次速度帧晚到
- **WHEN** 导航目标由代次 5 切换至代次 6，传输队列中滞留的一帧代次为 5 的非零速度消息在代次 6 开闸后到达安全门控
- **THEN** 安全门控识别 `motion_epoch != 6` 直接丢弃该帧，不向底盘输出旧目标速度
