## MODIFIED Requirements

### Requirement: 机载只读遥测共享页读取与样本年龄核验
当配置非空 `edge_telemetry_shm_path` 时，车端系统健康监控 SHALL 以只读方式映射 320 字节遥测共享页，对已打开文件描述核验字节长度与头部魔数、ABI 版本，并在最多 100 次有界重试内通过配对内存栅栏读取同代快照；读取成功后 MUST 按本机单调时钟校验调度延迟组及所配活跃业务网卡组的 `sample_mono_ns` 年龄不超过 `telemetry_max_age_ms`（默认 `2500` 毫秒）。路径重命名更换 inode 时 SHALL 自动重映射。

#### Scenario: 样本年龄超限判定为陈旧告警
- **WHEN** 遥测共享页序列号为偶数可读，但 `runq_sample_mono_ns` 距当前单调时钟超过 `2500` 毫秒（模拟写进程受压停更）
- **THEN** 健康监控立即将状态标记为 `telemetry_stale = true` 并下发保守限速，不将陈旧低延迟读数当作健康依据

#### Scenario: 默认空路径保持纯仿真兼容
- **WHEN** `edge_telemetry_shm_path` 为默认空字符串
- **THEN** 健康监控不尝试打开共享内存文件，维持原有传感器与底盘话题健康检查行为不变

#### Scenario: 已映射文件在两次读取间被截短
- **WHEN** 本次读取前发现同一 inode 的文件已不足 320 字节
- **THEN** 释放旧映射并返回文件长度错误，文件恢复完整后可重新映射并校验
