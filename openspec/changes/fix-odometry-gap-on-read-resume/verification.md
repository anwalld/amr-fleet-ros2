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
- 任务 1.1 至 1.3 完成。未运行 ROS 2 整栈或实车验证。1.4 已获本次正式共同夜跑授权，等待匹配冻结证据，验收前不归档。
