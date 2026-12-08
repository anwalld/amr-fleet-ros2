# robot 加固与边缘联动代码审查

审查日期为 2026-12-07（北京时间）。以 `hardening-and-edge-linkage` 工作树的未提交实现为对象，基线为远端 `main` 的 `7e2e9dc9c1e72a16ab87165e53d4224dd2f4a31b`。主检出停在更早的 `5136aaf`，本轮聚焦施工工作树的改动及其生产调用链。[审定设计](../../../openspec/changes/hardening-and-edge-linkage/design.md#施工门槛优先于下文草案) · [任务清单](../../../openspec/changes/hardening-and-edge-linkage/tasks.md)

共确认 **6 项 P1、1 项 P2**。优先修复运动代次的跨节点交接、Nav2 子目标终止判定和交管清空门禁，再以真实入口复测。P1 表示影响受管运动、关键降级或并发验收隔离。P2 表示会损害验收产物的可信度。四项已做本机定向复现，三项通过生产入口调用链确认，尚未做 ROS 2 迟到回调或实车验证。

## P1 · 运动代次与取消未决状态未传到运动链路

- **触发与影响。** 使用带代次的纯追踪通道时，门控初始代次为 0，生成端也默认从 0 起步。任务节点接到新目标后只更新自身成员，启用严格门控时，正常任务无法自行建立有效代次。若事先把两个节点参数手工设成同一代次，暂停或取消同样无法更新门控的有效代次和取消未决状态，门控仍可接受该代次内符合时效的命令。[任务派发](../../../src/robot_tasks/src/mission_runner_node.cpp#L1442) · [导航暂停](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L213) · [门控参数](../../../src/robot_teleop/src/cmd_vel_safety_gate_node.cpp#L25) · [跟踪器出帧](../../../src/robot_path_tracking/src/pure_pursuit_controller_node.cpp#L113)
- **修复与验收。** 将任务状态变化接入同一代次权威。启动时先确认门控生效，再开放生成端。暂停、取消、接管或急停切换时立即封住旧代次，恢复时重新分配。现有探针预置门控为 6，并自行构造 6、5 两代速度帧，只覆盖了门控比较。新增真实跟踪节点的任务启动、取消和恢复接线验证，观测取消未决期间连续输出零速以及恢复后新代次放行。[现有探针启动](../../../scripts/check_motion_epoch_and_health_latch.sh#L58) · [现有探针注入](../../../scripts/check_motion_epoch_and_health_latch.sh#L131)
- **证据。** 源码调用链。对应 R1、4.3、5.2、8.1。

## P1 · 上层报告取消终态时，Nav2 子目标可能仍在执行

- **触发与影响。** 已受理的 `NavigateToPose` 或 `FollowWaypoints` 子目标收到取消。序列节点发出异步取消请求后马上退出子目标执行分支，随后结束父目标并释放 `active_`。取消延迟、拒绝或丢失时，旧子目标仍可能执行，父节点已可接收下一条序列。子目标侧新加的生命周期对象创建时传入空取消回调，现有子目标仍用独立迟到保护，未接入槽的句柄、取消回执与终态跟踪。任务中枢侧也只调用 `async_cancel_goal`，未向状态机回填取消回执。[子目标生命周期接线](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L280) · [NavigateToPose 取消](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L469) · [FollowWaypoints 取消](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L647) · [释放父目标](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L237) · [任务中枢取消](../../../src/robot_tasks/src/mission_runner_node.cpp#L179)
- **修复与验收。** 把两个 Nav2 入口都接入真实子目标槽，区分句柄未到、取消请求已发、取消回执和子目标终态。取消回执拒绝或终态未到时进入受控停等，继续阻止下一受管目标。以模拟 Action 服务分别注入迟到接受、拒绝取消和延迟终态，验证父任务状态与下一目标准入。
- **证据。** 源码调用链。对应 R1、4.3。异步发取消后直接退出的路径在本次改动前已存在，本次接线仍保留该行为。

## P1 · 真实交管释放入口未调用已实现的足迹清空检查

- **触发与影响。** 持锁车辆报告到站并申请释放旧边或路口时，如果车体中心进入到站容差而车尾仍在冲突区，服务端仍可能释放匹配的路权并补授等待车辆。生产入口传入的 `release_gate` 只处理未对账资源与退避批量释放保护。SAT 门禁的调用点在单测里，生产入口未提供冲突区或位姿采样。[到站后释放](../../../src/robot_simulation/src/fleet_robot_agent_node.cpp#L1439) · [服务释放门禁](../../../src/robot_tasks/src/traffic_service.cpp#L723) · [释放后补授](../../../src/robot_tasks/src/traffic_reservation.cpp#L577) · [已实现的足迹门禁](../../../src/robot_tasks/src/traffic_reservation.cpp#L604) · [组件测试](../../../src/robot_tasks/test/traffic_reservation_test.cpp#L1111)
- **修复与验收。** 对已配置冲突区的实际释放路径，把 SAT 和现有持锁保护合并为同一事务前置条件。用新鲜可信位姿和膨胀足迹验证清空。通过真实释放服务注入车尾未出界、位姿过期、确认清空三种情形，核对锁是否保留、候车是否获授。
- **证据。** 源码调用链。对应 R3、3.3，并影响 3.4 退避后资源释放的验收。

## P1 · 监控在正常状态退出，TTL 到期后系统仍继续放行

- **触发与影响。** 两个消费者先收到正常健康包，监控随后退出或其话题中断。门控的过期分支只设置 `expired` 并清除恢复计数，输出仍取 `latched` 对应的限速。中枢同样只记录过期，接单仍只看 `stop_new_dispatch`。最后一包正常时，这两个标志原本都为假，因此仍按正常限速运行并接纳新远程任务。现有探针从已降级的限速包开始，覆盖的是已锁存后的保持。[门控过期状态](../../../src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp#L231) · [实际限速选择](../../../src/robot_teleop/src/cmd_vel_safety_gate_node.cpp#L188) · [中枢过期与取值](../../../src/robot_tasks/src/mission_runner_node.hpp#L1293) · [中枢接单门禁](../../../src/robot_tasks/src/mission_runner_node.hpp#L1362) · [现有探针](../../../scripts/check_motion_epoch_and_health_latch.sh#L140)
- **修复与验收。** 两个消费者使用同一过期与恢复决策。收到过健康包后，超时即进入保守限速和停接新单，恢复依赖连续新鲜窗口。保留首包前旁路语义。用真实健康话题从正常态开始断流，分别检查速度输出和接单服务，并验证恢复后的连续窗口门槛。
- **证据。** Mac 使用实际门控头文件和最小 `Twist` 类型编译 C++ 探针。正常包过期后得到 `expired=1 latched=0 stop_new_dispatch=0`。中枢结论来自源码。对应 R2、4.3、5.1、8.1。

## P1 · 监控代次持久化失败会重复发出旧代次

- **触发与影响。** 只配置遥测路径而保持默认空代次文件，或者代次文件位于无法写入的路径时，重启后的监控可能再次使用 generation 1，消息序号从 1 起步。仍活着的消费者按同代序号丢弃监控新包，直至新序号超过重启前的高水位。此前已降级时可能长期无法恢复，此前正常时可能迟迟收不到新的降级信号。生产函数对空路径直接返回 1，且打开、写入、重命名及目录同步失败均无失败信号。[监控默认配置和初始化](../../../src/robot_utils/src/system_monitor_node.cpp#L46) · [代次持久化](../../../src/robot_utils/include/robot_utils/edge_telemetry_reader.hpp#L324) · [序号发布](../../../src/robot_utils/src/system_monitor_node.cpp#L278) · [消费者过滤](../../../src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp#L245)
- **修复与验收。** 启用遥测时提供稳定可写的代次文件，串行化读增写，在持久化成功后才发布该代次。显式处理代次文件损坏、写盘失败和溢出。验收覆盖生产者重启且消费者持续运行、目录不可写与两个实例并发启动。
- **证据。** Mac C++ 探针直接调用持久化函数，空路径连续调用得到 `1 1`，不存在父目录的路径连续调用也得到 `1 1`。对应 R2、6.2。

## P1 · 并行批次可以分到同一个 ROS 域

- **触发与影响。** 同一主机同时启动两个独立 `local-pool` 批次。每次调用分别新建进程内分配器，都从 20 开始发号。进程组和产物目录虽各自独立，处于同一 DDS 发现范围的分片仍可能互相发现，导致服务请求、话题观测和验收结果串线。[分配器](../../../scripts/cluster_sim_batch.py#L101) · [每批初始化及环境注入](../../../scripts/cluster_sim_batch.py#L179)
- **修复与验收。** 在同一 DDS 发现范围内用跨进程域租约，租期覆盖该分片和其 ROS 子进程的整个存活期。用两个独立批次验证重叠时域号互异、结束后可复用，并在 ROS 2 下核验双方看不到对方的节点和服务。
- **证据。** 两个独立调用各派生一个无 ROS 的子进程，用文件屏障保证重叠运行，两个分片都报告域号 `20`。对应 R4、8.2。

## P2 · 本地批处理会发布任务标识不匹配或报告失败的验收产物

- **触发与影响。** 子进程退出 0，并在 attempt 目录留下自带的 `summary.json`。现有校验只验证三个键是否存在，未对其值和类型与当前任务、尝试及实际退出码做对账。错误汇总可以赢得排他 `COMMITTED` 并成为后续读取的结果。[汇总校验](../../../scripts/cluster_sim_batch.py#L140) · [校验与提交](../../../scripts/cluster_sim_batch.py#L221)
- **修复与验收。** 发布前严格核对 `job_id`、`attempt_id`、`exit_code` 与当前执行身份和结果。拒绝不一致的产物。回归测试让退出 0 的夹具写入错误 attempt、错误 job 和非零摘要退出码，逐项验证没有创建 `COMMITTED`。
- **证据。** 本机运行 `expected/attempt_1`，夹具退出 0，`COMMITTED` 实际指向含 `{"job_id":"other","attempt_id":9,"exit_code":7}` 的汇总。对应 R4、8.2。

## 核验记录

- 现有 `python3 -m unittest scripts/test_cluster_sim_batch.py -v` 通过 10/10，`git diff --check` 通过。上述定向反例另行执行，使用临时目录，结束后已清理。
- 4 项本机反例覆盖健康 TTL、监控代次持久化、并行批次域分配和错误摘要发布。其余结论有生产调用链定位，待在隔离 ROS 2 环境验证。其他并行工作树的改动、完整 VM 仿真和正式共同夜跑不在本轮复测范围。[现有验收记录](../../../openspec/changes/hardening-and-edge-linkage/verification.md) · [正式验收任务 9.4](../../../openspec/changes/hardening-and-edge-linkage/tasks.md#L53)
- 本轮审查的 `src/` 与 `scripts/` 已跟踪差异 SHA-256 为 `0a2dea8acbeadc0d55257dcf506affa32bd2cbfdbf22a6ab9cddabb2ee58e83e`，未跟踪文件校验清单的 SHA-256 为 `40b47e4e1b381a3fffa4434f18dbd96f6bee239709f1a9fb9d122e01c40350f7`。
