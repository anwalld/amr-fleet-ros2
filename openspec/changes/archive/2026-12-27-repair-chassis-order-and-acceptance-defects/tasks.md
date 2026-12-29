# Tasks

## 1. 评审与基线

- [x] 1.1（设计决策已定稿，待实施前基线核对）已完成三项评审决策定稿与两道阈值（默认 500 ms / 设计建议 2000 ms）规格同步；实施前仍须对齐最新主线，核对任务节点拆分后的调用路径。

## 2. 底盘与任务控制（P1）

- [x] 2.1（1）先在 src/robot_hardware/test/chassis_system_adapter_test.cpp 和 src/robot_hardware/test/chassis_hardware_interface_test.cpp 覆盖无首帧与启动宽限、500 ms 边界（恰好到期仍有效）、短暂中断（>500 ms 且 <=2000 ms）自动恢复且不补算空档、持续失联（设计建议默认 >2000 ms）进入故障态后拒绝自动恢复、仅 STATE、重新激活恢复和 mock。验证驱动与控制接口均不积分旧值。修改 src/robot_hardware/include/robot_hardware/chassis_system_adapter.hpp、src/robot_hardware/src/chassis_system_adapter.cpp、src/robot_hardware/src/chassis_driver_node.cpp、src/robot_hardware/include/robot_hardware/chassis_hardware_interface.hpp 和 src/robot_hardware/src/chassis_hardware_interface.cpp，验证重新激活及里程计和 TF 发布时间。
- [x] 2.2（2）在 src/robot_tasks/test/workflow_control_test.cpp 和 src/robot_tasks/test/mission_queue_test.cpp 复现 A 与 A_step_B 冲突。修改 src/robot_tasks/include/robot_tasks/mission_profile.hpp、src/robot_tasks/include/robot_tasks/mission_queue.hpp、src/robot_tasks/src/mission_queue.cpp、src/robot_tasks/include/robot_tasks/workflow_control.hpp、src/robot_tasks/src/workflow_control.cpp 和工作流入队路径，覆盖暂停、恢复、调度、取消及活动目标。
- [x] 2.3（3）在同一队列测试中复现 A 与 A_order_B 冲突，核对取消列表、活动目标和资源释放。将归属贯穿批次提交、排队和执行；修改 src/robot_tasks/include/robot_tasks/mission_restart_store.hpp 与 src/robot_tasks/CMakeLists.txt，并以 src/robot_tasks/test/mission_restart_store_test.cpp 验证新旧快照恢复、同名冲突拒绝与歧义隔离。复核并更新 src/robot_tasks/src/mission_runner_node.hpp、src/robot_tasks/src/mission_runner_node.cpp 及最新主线的 src/robot_tasks/src/mission_runner_facility_scenario.cpp、src/robot_tasks/src/mission_runner_station_orders.cpp、src/robot_tasks/src/mission_runner_restart.cpp。
- [x] 2.4（4）在 src/robot_hardware/test/chassis_packet_test.cpp 补齐合法缺省、非法尾字段、额外字段和空白，再修复 src/robot_hardware/src/chassis_packet.cpp。验证模拟器不应用损坏命令。
- [x] 2.5（5）在相同协议测试和实现中覆盖噪声后半帧头、全部切分点、连续帧、坏校验和及缓冲上限。确认有效帧恰好交付一次。

## 3. 验收与网关（P2）

- [x] 3.1（6）在 scripts/test_static_audit_fixes.py 隔离清单候选路径及其他检查，覆盖缺失、空、越界、散列失配、有效和普通模式。修改 scripts/dagu_nightly_evidence.py，验证 scripts/dagu_nightly.py 的终态、postcheck.json 与退出码。
- [x] 3.2（7）在 scripts/test_static_audit_fixes.py 补齐重启重放、并发、409、5xx、提交失败、旧 JSON 导入失败及回退测试。按已确认的 SQLite 方案修改 scripts/rest_api_gateway.py，切换后保留原 JSON、暂不自动清理历史记录，并保留内存模式。
- [x] 3.3（7）同机对照 100 与 10,000 条历史记录，预热后各测至少 30 个新增键，记录中位数、P95 和写入量。用数据库语句跟踪验证单键写入无全表扫描或全量序列化，逐键核对迁移结果。

## 4. 核验与验收

- [x] 4.1 在 Ubuntu 24.04 / ROS 2 Jazzy 运行 robot_hardware、robot_tasks 的 colcon 测试及 Python 离线回归，逐项保留修复前后证据。按实际修改补齐源码路径，执行接口覆盖、OpenSpec 严格校验、verify-change 与实施核验。
- [x] 4.2 纳入基于最新主线的冻结快照并通过正式共同夜跑验收（核对 `source.manifest` 与零问题 `postcheck.json`）
