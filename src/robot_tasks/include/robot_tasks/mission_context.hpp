#pragma once

#include <cstdint>
#include <string>

#include "robot_tasks/traffic_deadlock.hpp"
#include "robot_tasks/traffic_reservation.hpp"

namespace robot_tasks {

// 工单预占回滚需要恢复的锁表和索引。
struct TrafficLockState {
  RouteLockMap route_locks;
  RouteLockRevisionMap route_lock_revisions;
  RouteLockReservationMap route_locks_by_mission;
  std::uint64_t next_route_lock_revision = 0;
};

// TrafficService 在持久模式下复制这部分状态以规划完整事务。
struct TrafficRouteState : TrafficLockState {
  std::unordered_set<std::string> manual_route_blocks;
  // 各资源的等待队列（rolling 模式）与等待者编号。
  RouteWaitQueueMap route_wait_queues;
  std::uint64_t next_route_wait_sequence = 1;
  // M3：防饿死暂扣表，每次补授予重算。
  RouteHoldMap route_holds;
  // 3.4：rolling 退避全路径原子预占表（robot_id -> 预占资源集合）。
  std::unordered_map<std::string, std::vector<std::string>> active_backoff_reservations;
};

// 被 mission_runner_node 与拆出的组件共同读写的状态。
// 单线程执行器保证访问安全，不加锁。
struct MissionContext : TrafficRouteState {
  std::string station_file;
  bool traffic_intersection_locks_enabled = true;
  std::uint64_t traffic_service_epoch = 0;
  // whole_route = 入队时锁整条路径。rolling = 按边申请（默认）。
  std::string traffic_reservation_mode = "rolling";
  WholeRouteRetryWaitMap whole_route_retry_waits;
};

}  // namespace robot_tasks
