# Tasks

## 1. 修复与核验

- [x] 1.1 在 src/robot_hardware/test/chassis_system_adapter_test.cpp 复现无中间空读时短断流、持续失联及启动宽限，覆盖边界和恢复。
- [x] 1.2 修正 src/robot_hardware/src/chassis_system_adapter.cpp 接受测量前的判定顺序，复跑适配器及报文测试。
- [x] 1.3 复跑原时钟探针，核对 OpenSpec 严格校验、修改覆盖及缺陷账本。
- [ ] 1.4 纳入基于最新主线的冻结快照并通过正式共同夜跑验收（核对 `source.manifest` 与零问题 `postcheck.json`）
