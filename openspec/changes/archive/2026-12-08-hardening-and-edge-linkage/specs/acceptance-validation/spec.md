# Spec Delta

## ADDED Requirements

### Requirement: 无头回归分片隔离执行与按作业唯一采纳产物
批量回归与回放分片工具 SHALL 为每个并发分片分配互不冲突的独立 `ROS_DOMAIN_ID` 及以 `(job_id, attempt_id)` 隔离的临时输出目录；当同一 `job_id` 因超时重试存在多个并发或先后完成的 `attempt` 时，汇聚阶段 MUST 在本地汇聚目录持久化完整不可变产物后，排他创建指向它的相对链接并同步链接父目录对每个 `job_id` 仅采纳首份通过完整性校验的产物，幂等忽略后续迟到尝试的重复输出。

**实施范围：** R1/R2/R4 已审定解锁；`local-pool` 与远端 `lm-cluster` 细则见 `design.md`。

#### Scenario: 同一分片作业双尝试竞争提交产物
- **WHEN** 同一 `job_id` 的 `attempt_1` 与重试启动的 `attempt_2` 先后跑完并生成完整 `summary.json`
- **THEN** 最终汇总目录中该 `job_id` 恰好保留首份成功提交的一份结果，后续完成的尝试不覆盖且不重复计入统计

### Requirement: 新增运动代次与健康限速接口纳入覆盖门禁
所有新增的以 `"/"` 开头的 ROS 话题发布与服务接口 MUST 登记于 `docs/baseline/interface_coverage.tsv` 并关联有效的自动化验收用例，通过静态接口覆盖检查与拆分一致性门禁。

#### Scenario: 静态门禁全量通过
- **WHEN** 运行 `check_robot_interfaces_split.sh` 与 `lint_interface_coverage.py`
- **THEN** 旧接口包文件数仍严格为 10，所有新增消息位于对应领域接口包且话题覆盖检查零报错
