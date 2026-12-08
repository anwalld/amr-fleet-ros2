# robot 加固与边缘联动代码复审

2026-12-08（北京时间）。复审 `hardening-and-edge-linkage` 工作树在 `7e2e9dc9c1e72a16ab87165e53d4224dd2f4a31b` 上的已暂存实现，逐项核对上轮 7 个发现，再检查整改涉及的生产启动、回调顺序、断流恢复和分片超时。源码和脚本差异 SHA-256 为 `26f682db6e5fe6120c7014d45b1b1aed9ad09ed4c3fefad4d12388e1e61334dc`。[上轮审查](hardening-edge-linkage-code-review-2026-12-07.md) · [实施与验收记录](../../../openspec/changes/hardening-and-edge-linkage/verification.md#L433)

本轮发现 **6 项 P1**，其中 2 项用本机定向探针复现，4 项有源码调用链。上轮的监控代次持久化和本地汇总身份校验已见闭环。Nav2 子目标取消已增加受控停等和新目标门禁，同时引入了迟到取消回执可能封住新任务的回归。

## 上轮 7 项复核

| 上轮问题 | 复审结论 |
| --- | --- |
| P1-1 运动代次交接 | 探针使用的节点组合已能交接。仓库正式 launch 和接管、急停解除仍有缺口，见 P1-01、P1-02。 |
| P1-2 子目标取消 | 已接入子目标句柄、取消回执和终态。受控停等能阻止下一序列入场。迟到失败回执可封住已开始的新序列，见 P1-03。 |
| P1-3 交管足迹清空 | 实际释放服务具备可选门禁，生产启动仍缺冲突区和位姿输入，见 P1-04。 |
| P1-4 健康 TTL 过期 | 持续断流会触发降级。若恢复消息先于过期检查被处理，旧过期状态会被覆盖，见 P1-05。 |
| P1-5 监控代次持久化 | 源码已用文件锁、原子替换和目录同步，失败时不发布该代次。VM 测试证据沿用既有记录。 |
| P1-6 ROS 域租约 | 独立批次正常并发使用不同域。外层超时后，仍存活的子进程与已释放的租约可以重叠，见 P1-06。 |
| P2-7 汇总身份校验 | 本地发布前校验任务、尝试号和退出码，本轮重跑回归通过。 |

## P1-01 · 仓库启动入口无法同时提供带代次转发和门控

`cmd_vel_stack.launch.py` 在 `use_twist_mux=true` 时启动 `twist_mux` 和安全门控，只有 `use_twist_mux=false` 才启动自研 mux。新建的 `/cmd_vel_stamped → /muxed_cmd_vel_stamped` 转发只在自研 mux 内。跟踪 launch 又未打开 `publish_stamped_cmd`。因此即使通过任务节点成功同步代次，按现有 launch 启动也无法让带代次速度走完整条链。专项脚本手工同时启动自研 mux、门控和已启用标签的跟踪器，所以通过该用例无法覆盖 launch 缺口。建议用实际 launch 接通三段链路并保留兼容模式，对严格模式验证真实目标和旧代次拒收。[速度栈 launch](../../../src/robot_teleop/launch/cmd_vel_stack.launch.py#L31) · [跟踪 launch](../../../src/robot_bringup/launch/tracking.launch.py#L37) · [标签转发](../../../src/robot_teleop/src/cmd_vel_mux_node.cpp#L36) · [专项启动](../../../scripts/check_motion_epoch_and_health_latch.sh#L58)

## P1-02 · 接管或急停解除后，在途受管目标无法自动换代恢复

门控收到手动接管或急停时把本地 `active_motion_epoch_` 清零，但同步权威没有收到变化，跟踪器也仍保有旧代次。解除时门控只清接管或急停标志。同步客户端在此前两端都应答后直接返回，现有在途目标的带代次速度会持续被丢弃，直至发生新任务或另一次会分配代次的暂停恢复。建议将接管和急停的进入及解除接入同一代次权威，由权威完成封控、新代次分配和门控确认。验收固定同一个任务，分别操作接管和急停，确认解除后只接受新代次。[接管回调](../../../src/robot_teleop/src/cmd_vel_safety_gate_node.cpp#L104) · [急停服务](../../../src/robot_teleop/src/cmd_vel_safety_gate_node.cpp#L157) · [同步客户端](../../../src/robot_tasks/include/robot_tasks/motion_epoch_sync.hpp#L86) · [零代次拒绝](../../../src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp#L165)

## P1-03 · 旧目标的迟到取消失败回执可以封住新目标

若旧目标先到终态，其 token 已从状态机移除，随后新的序列可以获准启动。此时旧目标的取消失败回执即使被 `OnCancelReply` 忽略，导航序列与任务中枢的回调仍会无条件执行 `Seal(true)`。新的活动代次可被写成 0，跟踪器也可被置零。建议仅在回执改变了仍待结算的目标状态时触发封控，且旧目标封控指令不得覆盖新代次。验收用模拟服务固定回调顺序为旧目标终态、新目标激活、旧目标拒绝或未知句柄回执，观测新代次持续有效。[生命周期终态和取消回执](../../../src/robot_tasks/src/action_lifecycle_manager.cpp#L57) · [导航序列封控回调](../../../src/robot_tasks/src/navigate_sequence_server_node.cpp#L94) · [任务中枢封控回调](../../../src/robot_tasks/src/mission_runner_node.cpp#L186) · [封控写入](../../../src/robot_tasks/include/robot_tasks/motion_epoch_sync.hpp#L160)

## P1-04 · 生产交管没有加载触发 SAT 门禁的冲突区和位姿

任务中枢构造 `TrafficService` 后只接了授予回调。全仓搜索显示，写入冲突区和车辆足迹样本的调用只出现在 `traffic_clear_service_test.cpp`。生产服务中的 `conflict_polygons_` 因此保持为空，释放接口跳过 SAT 分支。原来的车尾仍在区内却已释放路权的风险在生产链路仍存在。建议从正式站点或地图配置装载冲突区，从可信里程计或位姿通道供给足迹及时间证据。用正常 launch 验证车尾未清空、位姿过期与确认清空三种情况的释放和补授行为。[生产构造](../../../src/robot_tasks/src/mission_runner_node.cpp#L419) · [门禁启用条件](../../../src/robot_tasks/src/traffic_service.cpp#L771) · [测试直接注入](../../../src/robot_tasks/test/traffic_clear_service_test.cpp#L862)

## P1-05 · 首个恢复包可跳过健康失效锁存

两个消费者收到新包时，先用新包的 `valid_until_mono_ns` 覆盖旧值，再检查新包是否超期。若上一包已超期，但恢复消息先于门控下一次 Tick 或中枢下一次接单检查，旧失效不会留下任何锁存。中枢没有新单触发检查时，较长的监控断流也可走这条路径。Mac 用实际门控头文件编译探针，最后一个正常包的 TTL 为 20，时刻 22 收到首个新鲜包。中间调用过期检查时得到 `latched=1 stop_new_dispatch=1`，直接处理新包时两项均为 0。建议接收新包前先结算上一包的 TTL，并让两端复用同一状态机。回归分别覆盖中间有检查和无检查，都要求连续 5 个恢复窗口。[门控消息路径](../../../src/robot_teleop/include/robot_teleop/cmd_vel_safety.hpp#L252) · [中枢检查及覆盖顺序](../../../src/robot_tasks/src/mission_runner_node.hpp#L1295) · [中枢接单检查](../../../src/robot_tasks/src/mission_runner_node.hpp#L1372)

## P1-06 · 分片超时时，仍活着的验收子进程可与复用域号重叠

批处理只杀外层 PGID，随后释放域租约。实际验收入口用 `setsid` 为仿真栈、用例各开进程组。正常路径会按各自 PGID 清理，但 EXIT 陷阱只显式清理栈，隔离模式下也跳过全局清扫。外层被强制超时后，已离开外层进程组的用例可能继续运行，而下一分片已经可使用原 ROS 域。本机用无 ROS 的短命模拟进程复现，批处理超时返回后独立会话子进程仍存活，同一域 220 已能重新取得，随后已清理该进程。建议让外层隔离单元拥有并回收整个进程树，在确认退出后释放域租约。用真实验收入口注入外层提前超时，确认所有子进程退出后域才可复用。[批处理超时清理](../../../scripts/cluster_sim_batch.py#L266) · [释放域租约](../../../scripts/cluster_sim_batch.py#L317) · [起栈与退出清理](../../../scripts/run_acceptance_baseline.sh#L158) · [独立用例进程组](../../../scripts/run_acceptance_baseline.sh#L209)

## 验证及验收状态

- 本机批处理测试通过 12/12，源码和脚本 `git diff HEAD --check` 通过。全工作区的同一检查会报告缺陷 TSV 的行尾制表符，对应空的第五列。两项定向反例已复现并清理。其余四项待隔离 ROS 2 验证。
- 正式 r4 夜跑的项目记录为 **7/8 阶段通过，验收 110/111**，`business:fleet_dispatch` 超时，未生成 `postcheck.json`。记录显示下单已受理且车辆进入执行，脚本仍依赖同步拿到短命 CLI 的应答。该夜跑结果沿用项目记录，本轮未重跑 VM 或正式验收。[r4 记录](../../../openspec/changes/hardening-and-edge-linkage/verification.md#L475) · [超时用例](../../../scripts/check_fleet_dispatch.sh#L96) · [任务 9.4](../../../openspec/changes/hardening-and-edge-linkage/tasks.md#L53)
