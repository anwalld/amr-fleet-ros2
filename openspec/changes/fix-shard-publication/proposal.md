## Why

回归分片能采纳错误结果或把输出写到另一个作业目录。机载遥测映射读到同 inode 的截短文件可能异常退出。修复现有合同的实现偏差，保持 ROS 接口、共享页 ABI、调度策略及默认值不变。

## What Changes

- 分片统一检查目录、任务身份、整数类型、成功状态和摘要持久化。只在回调测试内绕过环境代理访问回环服务器。
- 共享页在复用映射前检查已观测的文件长度，短文件走已有读取失败处理。
- 补充回归测试和仓库 README。

## Capabilities

### New Capabilities

### Modified Capabilities

- acceptance-validation
- edge-health-degradation

## Impact

涉及离线回归脚本及 robot_utils 共享页读取器。正式共同夜跑单独验收。
