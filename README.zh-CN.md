# AMR Fleet · ROS 2 多车任务调度与仿真

[English](README.md) · **简体中文**

在 Ubuntu 24.04 和 ROS 2 Jazzy 上，把站点订单分派给多台移动机器人，观察它们如何申请路权、通过交叉口、处理死锁并回报任务状态。仓库包含 21 个 ROS 2 包，提供轻量车队仿真、Gazebo 单车演示、Qt 6 调度台及自动化验收脚本。

第一次运行建议从**六车轻量仿真**开始。它使用运动学代理，可以在没有 Gazebo 图形界面的环境里观察调度与交管。需要检查传感器、导航和底盘联动时，再启动 Gazebo 演示。仿真结果不能证明实车安全性。

[构建](#构建) · [运行车队](#运行车队) · [压测与回放](#压测与回放) · [边缘监控](#边缘监控) · [验证](#验证)

## 从订单到车辆

```mermaid
flowchart LR
  order[站点与业务订单] --> runner[任务中枢]
  runner --> queue[任务队列与行为树]
  queue --> fleet[车队分配]
  fleet --> agent[车辆代理]
  agent --> traffic[路段预约与死锁处理]
  traffic --> agent
  agent --> nav[导航与路径跟踪]
  nav --> mux[速度仲裁与底盘]
  runner --> facilities[门禁与设施协同]
  runner --> console[Qt 调度台]
  traffic --> console
```

| 想了解的功能 | 源码入口 |
| --- | --- |
| 订单路由、排队、恢复和设施协同 | [robot_tasks](src/robot_tasks/src/) |
| 路权预约与死锁处理 | [traffic_reservation.cpp](src/robot_tasks/src/traffic_reservation.cpp)、[traffic_deadlock.cpp](src/robot_tasks/src/traffic_deadlock.cpp) |
| 车辆运动、地图与速度仲裁 | [robot_navigation](src/robot_navigation/)、[robot_path_tracking](src/robot_path_tracking/)、[robot_teleop](src/robot_teleop/) |
| 车体模型、底盘与传感器 | [robot_description](src/robot_description/)、[robot_hardware](src/robot_hardware/)、[robot_sensors](src/robot_sensors/) |
| 启动与仿真 | [robot_bringup](src/robot_bringup/launch/)、[robot_simulation](src/robot_simulation/) |
| 调度台与 ROS 桥接 | [robot_console_core](src/robot_console_core/)、[robot_console](src/robot_console/) |
| 健康监控与实验 | [robot_utils](src/robot_utils/)、[robot_experiments](src/robot_experiments/) |

接口按 core、navigation、mission、site、facility、fleet、business 七个领域拆分，包名以 `robot_interfaces_` 开头。[robot_interfaces](src/robot_interfaces/) 保留旧接口。查询话题、服务及其验收用例可从[接口覆盖表](docs/baseline/interface_coverage.tsv)入手。

## 构建

在已安装 [ROS 2 Jazzy](https://docs.ros.org/en/jazzy/Installation/Ubuntu-Install-Debs.html) 的 Ubuntu 24.04 机器上执行。首次使用 rosdep 时先运行一次 `sudo rosdep init`。

```bash
git clone https://github.com/anwalld/amr-fleet-ros2.git
cd amr-fleet-ros2
source /opt/ros/jazzy/setup.bash
sudo apt update
sudo apt install -y python3-colcon-common-extensions python3-rosdep ripgrep
rosdep update --rosdistro jazzy
rosdep install --from-paths src --ignore-src -y --rosdistro jazzy
MAKEFLAGS=-j2 colcon build --symlink-install --parallel-workers 2 \
  --cmake-args -DCMAKE_BUILD_TYPE=Release
source install/setup.bash
```

下面的命令都从仓库根目录执行。每个新终端都要加载工作区，多个终端使用同一个 `ROS_DOMAIN_ID`。在共享网络上选择空闲的域，避免接入其它仿真或实车。

## 运行车队

**终端一**启动六台运动学代理和调度中枢。默认使用 workshop 路网，rolling 模式按行进进度申请路权。启动后车辆可以保持空闲，批量下单见下一节。

```bash
source install/setup.bash
ros2 launch robot_bringup fleet_sim.launch.py fleet_size:=6 \
  network:=workshop traffic_reservation_mode:=rolling
```

**终端二**读取一帧交通状态。有桌面环境时可继续打开 Qt 调度台。

```bash
source install/setup.bash
ros2 topic echo --once /traffic/state robot_interfaces_mission/msg/TrafficState
ros2 run robot_console robot_console
```

[车队启动文件](src/robot_bringup/launch/fleet_sim.launch.py)还支持双向路段和短环路网 `workshop_2way`、仓库路网 `warehouse`。远程任务控制默认关闭。

**单车 Gazebo 演示**。先用 Ctrl+C 结束前面的车队进程，再运行下列命令。服务器上可追加 `gui:=false use_rviz:=false`。

```bash
ros2 launch robot_bringup amr_demo.launch.py
```

## 压测与回放

先关闭手工启动的仿真。下面的脚本自行启动六车、随机下单并采集两分钟，结束后回收进程。将 `rolling` 换成 `whole_route` 可以对比整条路线预约。

```bash
out="$PWD/log/fleet-$(date +%Y%m%d-%H%M%S)"
CONSOLE_CAPTURE=1 bash scripts/run_fleet_traffic_stress.sh 6 2 rolling "$out"
cat "$out/summary.json"
```

先看完成任务数、吞吐量和违规数，再用 `tasks.csv`、`state.csv`、`violations.csv`、`deadlocks.csv` 追溯时间线。退出码 0 表示未发现违规，仍需核对是否实际完成任务。退出码 1 表示有违规，2 表示车队未就绪。启用录制时另查 `console.jsonl` 和采集日志。历史实验见 [M2](docs/baseline/M2.md)、[M3](docs/baseline/M3.md) 和 [M4](docs/baseline/M4.md)。

## 边缘监控

可选接入 [monitor_system](https://github.com/anwalld/monitor_system)。两种接入方式相互独立，默认仿真均无需启用。

- **同机遥测**。Worker 的 `edge_telemetry_path` 和 robot 的 `edge_telemetry_shm_path` 指向同一个 320 字节共享页。设置 `active_nic_name` 为实际采集的网卡名，并确保监控进程能写入代次状态文件。读取器检查调度延迟和网卡样本的单调时间戳，默认超龄阈值为 2500 ms。样本失效时监控节点通过 `/system_health/speed_cap` 发布降级信息。详见[健康降级规格](openspec/specs/edge-health-degradation/spec.md)。
- **无头分片**。[cluster_sim_batch.py](scripts/cluster_sim_batch.py) 提供本地进程池和远端调用函数。远端需要另配 mTLS 客户端，支持 `allocate`、`submit`、`query-attempt`。分配和提交均接收命令、参数、超时、ROS 域和绝对工作目录，客户端据此计算相同任务指纹。目录要符合 Worker 的 `task.work_root_dir`。返回的 `stdout_tail` 须含摘要和 SHA-256，校验后每个作业仅通过 `COMMITTED` 采纳第一份成功结果。示例见[适配器测试](scripts/test_cluster_sim_batch.py)。

## 验证

```bash
# 在仓库根目录运行离线回归和静态检查
python3 -B -m unittest scripts.test_cluster_sim_batch scripts.test_static_audit_fixes tools.test_gov_audit_fixes
for check in scripts/lint_*.py; do python3 "$check" || exit 1; done
bash scripts/check_robot_interfaces_split.sh
for script in scripts/*.sh; do bash -n "$script" || exit 1; done

# 完成构建后运行 ROS 测试
colcon test --parallel-workers 2
colcon test-result --all --verbose
```

[GitHub Actions](.github/workflows/ci.yml) 使用 Docker 的 `--init` 回收分片超时后的孤儿进程。在常驻容器里用 `docker exec` 运行测试时，启动容器也要加 `--init`。CI 在无 GPU 环境排除 Gazebo 实时用例 `sim_model_runtime`。旧服务客户端审计 `bash scripts/check_robot_interfaces_legacy_usage.sh` 需要 ripgrep 和运行中的 ROS 图。正式共同夜跑有单独授权、互斥锁与冻结快照要求，流程见 [Dagu](dagu/README.md)。规格与验收入口见 [OpenSpec](openspec/specs/)、[用例表](scripts/acceptance_cases.tsv) 和[交接索引](docs/handoffs/README.md)。
