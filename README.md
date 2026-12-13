# AMR Fleet · Multi-robot task scheduling and simulation with ROS 2

**English** · [简体中文](README.zh-CN.md)

Dispatch orders to mobile robots and watch them reserve road segments, cross intersections, resolve deadlocks and report progress. The workspace runs on Ubuntu 24.04 with ROS 2 Jazzy. Its 21 ROS 2 packages include a lightweight fleet simulator, a single-robot Gazebo demo, a Qt 6 dispatch console and automated acceptance tests.

Start with the **six-robot simulation**. Kinematic agents let you explore dispatch and traffic control without a graphical Gazebo session. Use Gazebo to check how sensors, navigation and the mobile base work together. Simulation results alone cannot establish safety on physical robots.

[Build](#build) · [Run the fleet](#run-the-fleet) · [Stress testing and replay](#stress-testing-and-replay) · [Edge monitoring](#edge-monitoring) · [Verification](#verification)

## From order to robot

```mermaid
flowchart LR
  order[Stations and orders] --> runner[Mission coordinator]
  runner --> queue[Task queue and behavior tree]
  queue --> fleet[Fleet assignment]
  fleet --> agent[Robot agent]
  agent --> traffic[Segment reservations and deadlock handling]
  traffic --> agent
  agent --> nav[Navigation and path tracking]
  nav --> mux[Velocity arbitration and mobile base]
  runner --> facilities[Access control and facility coordination]
  runner --> console[Qt dispatch console]
  traffic --> console
```

| Feature | Source |
| --- | --- |
| Order routing, queuing, recovery and facility coordination | [robot_tasks](src/robot_tasks/src/) |
| Right-of-way reservations and deadlock handling | [traffic_reservation.cpp](src/robot_tasks/src/traffic_reservation.cpp), [traffic_deadlock.cpp](src/robot_tasks/src/traffic_deadlock.cpp) |
| Motion, maps and velocity arbitration | [robot_navigation](src/robot_navigation/), [robot_path_tracking](src/robot_path_tracking/), [robot_teleop](src/robot_teleop/) |
| Robot model, base and sensors | [robot_description](src/robot_description/), [robot_hardware](src/robot_hardware/), [robot_sensors](src/robot_sensors/) |
| Launch and simulation | [robot_bringup](src/robot_bringup/launch/), [robot_simulation](src/robot_simulation/) |
| Console and ROS bridge | [robot_console_core](src/robot_console_core/), [robot_console](src/robot_console/) |
| Health monitoring and experiments | [robot_utils](src/robot_utils/), [robot_experiments](src/robot_experiments/) |

The `robot_interfaces_` packages cover seven domains (core, navigation, mission, site, facility, fleet and business). [robot_interfaces](src/robot_interfaces/) retains legacy interfaces. The [interface coverage table](docs/baseline/interface_coverage.tsv) maps topics and services to acceptance tests.

## Build

Start on Ubuntu 24.04 with [ROS 2 Jazzy](https://docs.ros.org/en/jazzy/Installation/Ubuntu-Install-Debs.html) installed. If this is your first time using rosdep, run `sudo rosdep init` once before `rosdep update`.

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

Run the following commands from the repository root. Source the workspace in every terminal and use the same `ROS_DOMAIN_ID` throughout. On shared networks, choose an unused domain to avoid connecting to other simulations or physical robots.

## Run the fleet

**Terminal 1** starts six kinematic agents and the coordinator. The default workshop network uses rolling reservations to request segments as robots advance. Robots may stay idle until you submit orders. The next section shows how to generate a batch.

```bash
source install/setup.bash
ros2 launch robot_bringup fleet_sim.launch.py fleet_size:=6 \
  network:=workshop traffic_reservation_mode:=rolling
```

**Terminal 2** reads one traffic snapshot. If you have a desktop session, run the last command to open the Qt console.

```bash
source install/setup.bash
ros2 topic echo --once /traffic/state robot_interfaces_mission/msg/TrafficState
ros2 run robot_console robot_console
```

The [fleet launch file](src/robot_bringup/launch/fleet_sim.launch.py) also supports `workshop_2way` with bidirectional segments and short loops, and the `warehouse` network. Remote task control is disabled by default.

**Single-robot Gazebo demo** — Stop the fleet processes with Ctrl+C first. On a server, append `gui:=false use_rviz:=false`.

```bash
ros2 launch robot_bringup amr_demo.launch.py
```

## Stress testing and replay

Stop any simulation you started manually. The script launches six robots, generates random orders, records two minutes of data and cleans up its processes. Replace `rolling` with `whole_route` to compare against full-route reservations.

```bash
out="$PWD/log/fleet-$(date +%Y%m%d-%H%M%S)"
CONSOLE_CAPTURE=1 bash scripts/run_fleet_traffic_stress.sh 6 2 rolling "$out"
cat "$out/summary.json"
```

Check completed tasks, throughput and violations first. Reconstruct the timeline from `tasks.csv`, `state.csv`, `violations.csv` and `deadlocks.csv`. Exit code 0 means no violations were detected. Check separately that tasks actually finished. Code 1 indicates violations and 2 means the fleet was not ready. If recording was enabled, inspect `console.jsonl` and the capture log. See [M2](docs/baseline/M2.md), [M3](docs/baseline/M3.md) and [M4](docs/baseline/M4.md) for earlier experiments.

## Edge monitoring

[monitor_system](https://github.com/anwalld/monitor_system) offers two independent integrations. Both are optional for the default simulation.

- **Local telemetry** — Point the Worker's `edge_telemetry_path` and the robot's `edge_telemetry_shm_path` at the same 320-byte shared page. Set `active_nic_name` to the monitored interface and give the monitor write access to the generation state file. The reader checks monotonic timestamps on scheduler latency and NIC samples. The default age limit is 2500 ms. The monitoring node publishes a reduced speed limit on `/system_health/speed_cap` when samples become invalid. See the [health degradation specification](openspec/specs/edge-health-degradation/spec.md).
- **Headless simulation shards** — [cluster_sim_batch.py](scripts/cluster_sim_batch.py) supports a local process pool and remote calls. Remote execution requires a separate mTLS client with `allocate`, `submit` and `query-attempt`. Pass the same command, arguments, timeout, ROS domain and absolute working directory to allocation and submission so the client computes matching task fingerprints. The directory must comply with the Worker's `task.work_root_dir`. The returned `stdout_tail` must include a summary and SHA-256 digest. After verification, only the first successful result per job is accepted through `COMMITTED`. See the [adapter tests](scripts/test_cluster_sim_batch.py).

## Verification

```bash
# Run offline regression tests and static checks from the repository root
python3 -B -m unittest scripts.test_cluster_sim_batch scripts.test_static_audit_fixes tools.test_gov_audit_fixes
for check in scripts/lint_*.py; do python3 "$check" || exit 1; done
bash scripts/check_robot_interfaces_split.sh
for script in scripts/*.sh; do bash -n "$script" || exit 1; done

# Run ROS tests after building
colcon test --parallel-workers 2
colcon test-result --all --verbose
```

[GitHub Actions](.github/workflows/ci.yml) uses Docker's `--init` to reap orphan processes after shard timeouts. Start long-lived containers with `--init` too if you run tests via `docker exec`. GPU-free CI excludes the live Gazebo test `sim_model_runtime`. The legacy service client audit (`bash scripts/check_robot_interfaces_legacy_usage.sh`) requires ripgrep and a running ROS graph. Formal joint nightly runs require separate authorization, a lock and a frozen snapshot. See [Dagu](dagu/README.md), [OpenSpec](openspec/specs/), the [acceptance cases](scripts/acceptance_cases.tsv) and the [handoff index](docs/handoffs/README.md).
