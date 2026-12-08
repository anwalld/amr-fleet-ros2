# Tasks

## 执行前必读

R1–R4 已于 2026-12-06 经用户审定解锁，严格按 `design.md` 的 R1–R4 审定合同实施。验收须保留故障注入证据；不得用结构校验代替工程测试；全部任务完成前严禁启动正式夜跑，仅允许使用本机隔离容器或 VM 进行单次 1 小时以内的轻量测试。

## 1. 施工前置：对齐主线与独立 worktree

- [x] 1.1 执行 `git fetch origin main`，基于最新 `origin/main`（须包含 `src/robot_tasks/src/mission_runner_node.hpp` 等 6 文件拆分）在 `/Users/mima0000/CLionProjects/robot-worktrees/hardening-and-edge-linkage` 创建独立 worktree 与分支，并把本变更目录同步过去；以 `git worktree list --porcelain` 与 `ls src/robot_tasks/src/mission_runner_*.cpp` 输出 5 个编译单元为完成判据。

## 2. 领域接口新增（`robot_interfaces_navigation`）

- [x] 2.1 新增 `src/robot_interfaces_navigation/msg/StampedMotionCommand.msg` 与 `src/robot_interfaces_navigation/msg/HealthSpeedCap.msg`（字段严格按 `design.md` 与设计补充文档定义），并注册到 `src/robot_interfaces_navigation/CMakeLists.txt`；以 `bash scripts/check_robot_interfaces_split.sh` 零报错（旧包仍为 10 个文件）及 VM 上 `colcon build --packages-select robot_interfaces_navigation` 成功为完成判据。

## 3. 交管持久化、包络清空与全退路预占（`robot_tasks`）

- [x] 3.1 新增 `src/robot_tasks/include/robot_tasks/traffic_wal_store.hpp`、`src/robot_tasks/src/traffic_wal_store.cpp` 与 `src/robot_tasks/test/traffic_wal_store_test.cpp`：实现 `.new` 写入 → `fsync` → `rename` → 父目录 `fsync`、CRC 校验失败全局封控、重启 `service_epoch + 1` 落盘；单测覆盖“落盘后重启纪元递增”“CRC 损坏进入封控”“空目录参数零磁盘 IO”。
- [x] 3.2 修改 `src/robot_tasks/include/robot_tasks/traffic_service.hpp`、`src/robot_tasks/src/traffic_service.cpp` 与 `src/robot_tasks/include/robot_tasks/mission_context.hpp`：新增参数 `traffic_persistence_dir`（默认空），授予前调用持久化，重启恢复持久锁并保持未对账（含离线）车辆占区封控，收口 `mission_runner_station_orders.cpp` 的订单入队失败回滚及 `mission_runner_facility_scenario.cpp` 的任务资源清理；在 `src/robot_interfaces_mission/srv/` 新增 `/v3/preview_traffic_reservation_clear` 与 `/v3/clear_traffic_reservation_if_matches` 实现 R3 审定的按 owner 整组人工核验清场（绑定 `service_epoch`、`expected_owner_id`、`(resource_ids, resource_revisions)`、`resume_robot_ids` 与审计原因），保留 `/v2` 签名与旧行为不动；在 `src/robot_tasks/test/traffic_clear_service_test.cpp` 覆盖“离线车占区拒绝转授”“既有 `/v2` 清场不能解除未对账占用”及 `/v3` 清场“旧预览失效、同 owner 重获失效、重启重放失效、匹配后推进代次并同事务落盘补授”。
- [x] 3.3 新增 `src/robot_tasks/include/robot_tasks/swept_envelope.hpp`、`src/robot_tasks/src/swept_envelope.cpp` 与 `src/robot_tasks/test/swept_envelope_test.cpp`（SAT 判定含膨胀余量、后悬与外摆的矩形包络与冲突多边形无交集），并接入 `src/robot_tasks/include/robot_tasks/traffic_reservation.hpp` 与 `src/robot_tasks/src/traffic_reservation.cpp` 的可选释放校验；在 `src/robot_tasks/test/traffic_reservation_test.cpp` 补充“弯道车尾未出界拒绝释放”用例。
- [x] 3.4 在 `src/robot_tasks/src/traffic_service.cpp` 的 rolling 退避发布前复核并提交权威全退路预占；配套调整 `src/robot_tasks/include/robot_tasks/mission_context.hpp`、`src/robot_tasks/include/robot_tasks/traffic_deadlock.hpp`、`src/robot_tasks/src/traffic_deadlock.cpp`、必要的既有路权申请与释放路径，以及 `src/robot_simulation/src/fleet_robot_agent_node.cpp` 的按路径逐段执行。以 `src/robot_tasks/test/traffic_deadlock_test.cpp` 及对应真实入口定向验证覆盖：第三车申请中间路段排队、版本变化与终点冲突不部分提交或发令、逐段到站不释放后程、取消/改道/失联保留未证清空资源。没有可验证的清空证据或指令归属时，不启用生产路径；正式夜跑只在 9.4。
- [x] 3.5 将上述新源文件与测试注册到 `src/robot_tasks/CMakeLists.txt`（必要依赖写入 `src/robot_tasks/package.xml`），VM 上 `colcon build --packages-select robot_tasks && colcon test --packages-select robot_tasks` 0 失败 0 跳过。

## 4. 异步动作末代取消补偿与常驻行为树（`robot_tasks`）

- [x] 4.1 新增 `src/robot_tasks/include/robot_tasks/action_lifecycle_manager.hpp`、`src/robot_tasks/src/action_lifecycle_manager.cpp` 与 `src/robot_tasks/test/action_lifecycle_manager_test.cpp`（零 ROS 依赖，回调注入取消与代次失效）；单测覆盖“末代 halt 后句柄迟到自动补发取消”“连续双目标逆序回执旧 token 不污染新目标”“取消被拒进入受控停等”。
- [x] 4.2 新增 `src/robot_tasks/include/robot_tasks/async_mission_bt_executor.hpp`、`src/robot_tasks/src/async_mission_bt_executor.cpp` 与 `src/robot_tasks/test/async_mission_bt_executor_test.cpp`（`BT::StatefulActionNode` + `BT::ReactiveSequence` 常驻树，`onHalted()` 调用 `HaltSlot`），保留全部既有 `Tick*BehaviorTree` 不改（当前基线 11 个定义）；单测覆盖前置条件失守触发 halt 与撤销登记。
- [x] 4.3 在 `src/robot_tasks/src/navigate_sequence_server_node.cpp`、`src/robot_tasks/src/mission_runner_node.hpp`、`src/robot_tasks/src/mission_runner_node.cpp`、`src/robot_tasks/src/mission_runner_fleet.cpp`、`src/robot_tasks/src/mission_runner_station_orders.cpp` 与 `src/robot_tasks/src/mission_runner_restart.cpp` 中接入请求表（替换分散的代次过滤为统一槽状态机，保留既有对外行为）并订阅 `/system_health/speed_cap` 的 `stop_new_dispatch` 暂停接纳新远程订单；VM 上 `robot_tasks` 全量单测通过。

## 5. 带代次速度交接与锁存式健康限速（`robot_teleop` / `robot_path_tracking`）

- [x] 5.1 修改 `src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp`，新增 `EvaluateStampedMotionCommand` 与 `UpdateLatchedHealthSpeedCap` 纯函数；在 `src/robot_teleop/test/cmd_vel_safety_test.cpp` 覆盖“旧 `motion_epoch` 晚到帧丢弃”“未来/超龄时戳拒绝”“TTL 过期不放宽”“实例换代首包不放宽”“新实例连续 5 窗恢复后解除”“同实例乱序旧 `msg_seq` 忽略”。
- [x] 5.2 修改 `src/robot_teleop/src/cmd_vel_mux_node.cpp` 与 `src/robot_teleop/src/cmd_vel_safety_gate_node.cpp`（透传 `/cmd_vel_stamped` → `/muxed_cmd_vel_stamped`，订阅 `/system_health/speed_cap` 执行锁存，保留原 `Twist` 通道与 `allow_untagged_twist` 默认 `true`），修改 `src/robot_path_tracking/src/pure_pursuit_controller_node.cpp` 可选发布带代次命令；同步更新 `src/robot_teleop/CMakeLists.txt`、`src/robot_teleop/package.xml`、`src/robot_path_tracking/CMakeLists.txt`、`src/robot_path_tracking/package.xml`；VM 上对应包单测全通过。

## 6. 机载遥测共享页消费与健康降级（`robot_utils`）

- [x] 6.1 新增 `src/robot_utils/include/robot_utils/lm_edge_telemetry_abi.h`（与 `monitor_system` 的 `common/include/lm/lm_edge_telemetry_abi.h` 字节级一致，含 `static_assert(sizeof == 320)`）与 `src/robot_utils/include/robot_utils/edge_telemetry_reader.hpp`（`fstat` 验长、头部校验、`ACQUIRE` 首读 + 载荷后 `ACQUIRE` 栅栏 + 100 次重试、`dev:ino` 变化重映射）。
- [x] 6.2 修改 `src/robot_utils/src/system_monitor_node.cpp`：新增参数 `edge_telemetry_shm_path`（默认空）、`telemetry_max_age_ms`（2500）、`active_nic_name`、`runqlat_p99_warn_us`（5000）、`evict_windows`（3）、`recover_windows`（5），发布 `/system_health/speed_cap`；新增 `src/robot_utils/test/edge_telemetry_monitor_test.cpp`（用临时文件模拟写者，覆盖样本超龄判陈旧、连续越限降级、连续恢复解除、写者停在奇数代返回失败）并更新 `src/robot_utils/CMakeLists.txt` 与 `src/robot_utils/package.xml`；VM 上 `colcon test --packages-select robot_utils` 通过。

## 7. Qt 调度台位姿快照交换（`robot_console` / `robot_console_core`）

- [x] 7.1 修改 `src/robot_console/include/robot_console/ros_bridge.hpp` 与 `src/robot_console/src/ros_bridge.cpp`：位姿改为写时复制 `std::shared_ptr<const FleetPoseMap>` + `std::atomic_load/atomic_store` + 单次合并唤醒，事务/事件信号保持原排队；新增 `src/robot_console/test/pose_snapshot_exchange_test.cpp` 并注册到 `src/robot_console/CMakeLists.txt`，覆盖“慢帧期间只取最新完整快照、仅一次未消费唤醒”“事务/事件按序不丢”；在 `robot_console_core` 接入实时地图帧读取和按车入站计数窗口，回放仍走原有位姿信号；迁移 `console_ops_acceptance.cpp` 到最新快照并保留速度、时间戳断言。确认冒烟统计仍计算里程计输入数，`RosBridge` 仍无任何 publisher。

## 8. 验收门禁与分片批处理工具（`scripts` / `docs/baseline`）

- [x] 8.1 在 `docs/baseline/interface_coverage.tsv` 与 `scripts/acceptance_cases.tsv` 登记 `/cmd_vel_stamped`、`/muxed_cmd_vel_stamped`、`/system_health/speed_cap`、`/v3/preview_traffic_reservation_clear`、`/v3/clear_traffic_reservation_if_matches`（及 R1 若新增的 `"/"` 前缀代次同步服务），新增 `scripts/check_motion_epoch_and_health_latch.sh`（正文包含上述字面量话题与服务名，含超时保护与夜跑锁检查）；以 `python3 scripts/lint_interface_coverage.py`、`python3 scripts/lint_script_timeouts.py`、`bash -n scripts/*.sh` 零报错为完成判据。
- [x] 8.2 新增纯标准库 `scripts/cluster_sim_batch.py` 与 `scripts/test_cluster_sim_batch.py`（独立 `ROS_DOMAIN_ID` 20..220 分配、`<work_root>/<job_id>/attempt_<n>/` 隔离、按 R4 排他发布指向完整不可变 attempt 的 `COMMITTED` 相对链接、`local-pool` 后端与对接 `monitor_system` mTLS 票据合同的远端 `lm-cluster` 后端），并为 `scripts/run_acceptance_baseline.sh` 增加显式隔离模式（`KEEP_ROS_DOMAIN_ID=1` + 进程组 `PGID` 清理）；以 `python3 -m unittest scripts/test_cluster_sim_batch.py` 通过（含双 attempt 竞争、发布前崩溃重试、发布后重启可读、远端桩调用与遇夜跑锁拒接）为完成判据。

## 9. 整体集成核验

- [x] 9.1 宿主机与 VM 运行全部静态门禁：`bash scripts/check_robot_interfaces_split.sh`、`bash scripts/check_robot_interfaces_legacy_usage.sh`、`python3 scripts/lint_interface_coverage.py`、`python3 scripts/lint_case_map.py`、`python3 scripts/lint_assertion_alternation.py`、`python3 scripts/lint_service_response.py`、`python3 -m py_compile scripts/*.py tools/*.py`、`openspec validate hardening-and-edge-linkage --strict`，全部零报错。
- [x] 9.2 在施工 worktree 执行 `python3 /Users/mima0000/CLionProjects/robot/tools/robot_guard.py verify-change --worktree "$PWD" --change "hardening-and-edge-linkage"`，确认 `git status` 全部受控代码改动均被本变更文档覆盖。
- [x] 9.3 VM 上全工作区 `colcon build --symlink-install --cmake-args -DCMAKE_BUILD_TYPE=Release && colcon test --parallel-workers 2 && colcon test-result --all --verbose`，既有单测与新增单测 0 失败 0 跳过，结果记入 `openspec/changes/hardening-and-edge-linkage/verification.md`。
- [x] 9.4 纳入基于最新主线的冻结快照并通过正式共同夜跑验收（核对 source.manifest 与零问题 postcheck.json）。

## Workflow follow-up

- 正式共同夜跑须经用户单独授权后按持锁协调者流程启动，未取得匹配全部改动哈希的正式产物前严禁勾选 9.4。
- 实施完成后执行 `/opsx:verify`，再按授权约定提交 PR、等待 CI 通过并 `/opsx:archive`。
