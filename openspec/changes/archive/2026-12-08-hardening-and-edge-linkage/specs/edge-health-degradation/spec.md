# Spec Delta

## Purpose
定义车端健康监控通过本机只读遥测共享页消费宿主机调度排队延迟与活跃业务网卡指标、核验逐项单调时钟样本年龄，并向速度安全门控与任务执行中枢输出锁存式（Latch）保守限速及停派新单信号的行为契约。

## ADDED Requirements

### Requirement: 机载只读遥测共享页读取与样本年龄核验
当配置非空 `edge_telemetry_shm_path` 时，车端系统健康监控 SHALL 以只读方式映射 320 字节遥测共享页，对已打开文件描述核验字节长度与头部魔数、ABI 版本，并在最多 100 次有界重试内通过配对内存栅栏读取同代快照；读取成功后 MUST 按本机单调时钟校验调度延迟组及所配活跃业务网卡组的 `sample_mono_ns` 年龄不超过 `telemetry_max_age_ms`（默认 `2500` 毫秒）。路径重命名更换 inode 时 SHALL 自动重映射。

**实施范围：** R2 与 6.1/6.2 已审定解锁（对齐 `monitor_system` 320B ABI）；换代权威与 5 窗恢复核验细则见 `design.md`。

#### Scenario: 样本年龄超限判定为陈旧告警
- **WHEN** 遥测共享页序列号为偶数可读，但 `runq_sample_mono_ns` 距当前单调时钟超过 `2500` 毫秒（模拟写进程受压停更）
- **THEN** 健康监控立即将状态标记为 `telemetry_stale = true` 并下发保守限速，不将陈旧低延迟读数当作健康依据

#### Scenario: 默认空路径保持纯仿真兼容
- **WHEN** `edge_telemetry_shm_path` 为默认空字符串
- **THEN** 健康监控不尝试打开共享内存文件，维持原有传感器与底盘话题健康检查行为不变

### Requirement: 持续劣化触发降级与停派新车队订单
当样本新鲜且宿主机 `runq_p99_us`（`runqlat_p99_us`）或当前活跃业务网卡 RTT/重传率连续 `evict_windows`（默认 `3`）个采样窗口越过告警阈值时，健康监控 SHALL 发布携带持久化单调递增 `monitor_generation`、同代严格递增 `msg_seq`、逐项 `sample_mono_ns`、保守速度上限与 `stop_new_dispatch = true` 的健康限速指令；任务中枢收到 `stop_new_dispatch = true` 时 SHALL 复用同一锁存状态机暂停接纳新的远程车队订单，同时允许已在途任务受控收尾。

#### Scenario: 排队延迟连续越限触发降级与停接新单
- **WHEN** 本机 `runq_p99_us` 连续 3 个窗口高于配置阈值且样本新鲜
- **THEN** 健康监控发布保守限速与 `stop_new_dispatch = true`，新提交的车队站点订单被暂缓或拒绝派发，已在执行的当前路段任务正常收尾

### Requirement: 速度安全门控锁存保守限速与滞回解除
速度安全门控收到健康限速消息后 SHALL 锁存（Latch）已生效的保守线速度与角速度上限，并与其他运行时及区域限速取最小值。当消息 `valid_until_mono_ns` 届满、健康监控停止刷新或监控进程重启递增 `monitor_generation` 换代时，安全门控 MUST 继续维持已锁存的保守限速而不自动放宽（随机 `monitor_instance_id` 改变不作为接管证明，旧代迟到帧一律丢弃）；仅当当前活跃 `monitor_generation` 按严格递增 `msg_seq` 持续上报、且消费端独立核验所有必需指标的 `sample_mono_ns` 均严格前进并连续 `recover_windows`（默认 `5`）个新鲜正常窗口后，方可解除该锁存上限。

#### Scenario: 监控进程异常退出期间限速保持不放宽
- **WHEN** 安全门控已锁存 `0.15 m/s` 健康限速，随后健康监控进程退出导致超过 `valid_until_mono_ns` 无新消息
- **THEN** 安全门控标记健康证据过期告警，但有效线速度上限继续保持不高于 `0.15 m/s`

#### Scenario: 监控进程重启换代首包不误放宽
- **WHEN** 安全门控处于锁存限速态，监控进程重启以严格更高的 `monitor_generation` 启动但尚未完成连续 5 个不同新鲜正常窗口验证
- **THEN** 安全门控在完成连续恢复滞回前保持原锁存上限不放宽
