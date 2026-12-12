## 1. 修复与验证

- [x] 1.1 修复 `scripts/cluster_sim_batch.py`，在 `scripts/test_cluster_sim_batch.py` 覆盖目录隔离、分配与提交的指纹字段一致、短写和带正确摘要哈希的失败结果。
- [x] 1.2 修复 `src/robot_utils/include/robot_utils/edge_telemetry_reader.hpp`，在 `src/robot_utils/test/edge_telemetry_monitor_test.cpp` 覆盖同一 inode 截短及恢复。
- [x] 1.3 在 `scripts/test_static_audit_fixes.py` 隔离回环代理，让 `scripts/check_robot_interfaces_legacy_usage.sh` 在扫描异常时失败，在 `.github/workflows/ci.yml` 检查每份脚本和分片回归，复跑离线测试、静态检查和 OpenSpec 核验，更新 README。
- [ ] 1.4 纳入基于最新主线的冻结快照并通过正式共同夜跑验收（核对 `source.manifest` 与零问题 `postcheck.json`）。
