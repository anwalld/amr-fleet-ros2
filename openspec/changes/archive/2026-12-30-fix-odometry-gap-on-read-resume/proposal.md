# Proposal

## Why

控制循环暂停后首次读取就收到 ODOM 时，旧时间戳在超时检查之前被覆盖。实测间隔 501 ms 仍允许积分，2001 ms 仍未锁存。

## What Changes

让同轮到达的新帧也遵循原有的短时恢复和持续失联规则。保持阈值、外部接口、模拟后端及启动策略不变。

## Capabilities

### New Capabilities

无。

### Modified Capabilities

- `chassis-feedback`：明确两帧之间没有中间读取时的恢复行为。

## Impact

范围限于 robot_hardware 适配器和单元测试。两个底盘入口使用同一结果，无新增依赖。
