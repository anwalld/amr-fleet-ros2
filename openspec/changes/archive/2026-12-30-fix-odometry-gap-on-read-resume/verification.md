# Verification Report

2026-12-29，fix/repair-chassis-order-and-acceptance-defects，基线 1c7e903。

## 设计与实现

提案、设计、chassis-feedback 增量规格和任务覆盖 1 条需求、3 个场景。现有阈值、启动配置与驱动接口保持不变。旧逻辑先在 ApplyPacket 写入接收时间，Read 的最终判定只能看到年龄为零的帧。修复在 src/robot_hardware/src/chassis_system_adapter.cpp:267 先对旧基准判定，读后仍按 :167 给出最终结果。同一批报文使用同一个单调时钟读数，恢复标志在本次读取内保持为真。

| 场景 | 验证与结论 |
|---|---|
| 短中断 | src/robot_hardware/test/chassis_system_adapter_test.cpp:340。500 ms 正常，501 ms 与 2000 ms 立即收到两帧时更新测量但不积分，下一周期恢复。 |
| 持续失联 | 同一测试 2001 ms 断言读取失败、有效测量序号不变、速度归零、后续帧不能解锁。显式激活后第一帧不积分。 |
| 启动宽限 | src/robot_hardware/test/chassis_system_adapter_test.cpp:379。首次读取延迟 2001 ms，分别验证启用与禁用首帧锁存。 |

## 本地证据

- Mac 上用 Apple Clang C++17 直接构建适配器、协议、运动学和 mock 后端，链接本地 GoogleTest。两个新增测试修复前 0/2 通过，修复后 2/2，重复 100 轮均通过。两个测试文件合计 43/43 通过。
- 本机主检出 local-archive/resume-20261229/ 保存 read.cpp、out.txt、gap-after.txt、gap-red.log、gap-green.log、gap-repeat.log。对照 500、501、2000、2001 ms 各自空读或同轮收到新帧，按 timeout、latch、integrable 字段比对，原版本 3/8 不符，修复后 0/8 不符。
- 五项静态检查、git diff --check、OpenSpec 严格校验通过。robot_guard.py verify-change 覆盖 2/2，check-defects 首轮 fixed，escalate=false。

## 正式共同夜跑与实施核验

2026-12-30 北京时间 00:18:47 至 05:00:13，作业 `odom-gap-20261229-r1` 终态 passed，退出码 0。被测提交 `790ef23f7b9b336e8cc2166aba4b225a6f7d0787` 包含冻结时最新主线 `1e2516c`。本次验证覆盖仿真及软件路径，未做实车试验。

- 重新校验虚拟机工作区，并从被测提交重新导出全部文件逐项比对，1,103/1,103 匹配，包括该提交的全部 9 项改动。清单 SHA-256 为 `fef490da2234153f74b83a4cec2551c6e039b658ff3fc621ee76d5d24f846663`。
- 八阶段 8/8。编译 21/21 包，单测 781/781，零错误、失败或跳过。适配器 GTest XML 中 `Read_GapBeforeFreshBatch_DoesNotBackfillOrBypassLatch` 与 `Read_LateFirstPacket_RespectsStartupLatchPolicy` 均已执行并通过。
- 当前登记表验收 111/111，含 `ops:udp_chassis`（10 秒）。固定历史参考不可比较，未据此作性能比较。演示 4/4，交通压测 6/6 组各 30 分钟，死锁场景 9/9。调度台 Ops 10/10、Alarm 3/3，重启 4/4、控制场景 10/10，报告已生成。
- `shared-rework` 后验七项齐备，`postcheck.json` 和终态的 `issues` 均为空。证据位于测试机 `~/nightly/2026-12-30-odom-gap-20261229-r1/` 下的 report.md、postcheck.json、stage3_acceptance/acceptance/results.tsv，以及 `~/robot-dagu-workspaces/odom-gap-20261229-r1/` 下的 control/source.manifest 和 workspace/build/robot_hardware/test_results/robot_hardware/chassis_system_adapter_test.gtest.xml。
- 任务 4/4，新增要求 1/1，场景 3/3。实现沿用原有时钟与阈值，无遗留验收项。归档只改文档，不改变本轮被测源码。
