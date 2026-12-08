#pragma once

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "robot_tasks/swept_envelope.hpp"

namespace robot_tasks {

struct RouteLockReservation {
  std::string mission_id;
  std::vector<std::string> route_lock_ids;
  // 路权表里记的占用者。M3 起 whole_route 也用车辆号；为空表示占用者就是任务号（旧调用）。
  std::string owner_id;
};

using RouteLockMap = std::unordered_map<std::string, std::string>;
using RouteLockRevisionMap = std::unordered_map<std::string, std::uint64_t>;
using RouteLockReservationMap = std::unordered_map<std::string, RouteLockReservation>;

std::uint64_t GenerateTrafficServiceEpoch();

struct TrafficBlockRequest {
  std::string from_station;
  std::string to_station;
  std::string reason;
  bool stations_known = false;
  bool route_exists = false;
};

struct TrafficReservationDecision {
  bool success = false;
  bool mutate_state = false;
  std::string resource_id;
  std::string owner_id;
  std::string message;
};

struct TrafficClearDecision {
  bool success = false;
  bool erase_resource = false;
  std::string resource_id;
  std::string owner_id;
  std::string release_mission_id;
  std::string message;
};

struct TrafficDeadlockDecision {
  bool deadlocked = false;
  std::vector<std::string> mission_ids;
  std::vector<std::string> conflict_resource_ids;
  std::vector<std::string> conflict_station_ids;
  std::vector<std::string> descriptions;
  std::string message = "no traffic deadlock detected";
};

// ---------------------------------------------------------------------------
// M2 滚动申请 + 等待队列
//
// 占用者是车辆号（不再是任务号）。车在站点 A、下一站 B 时申请“路段 A–B + 路口 B”
// 一组资源；申请不到不拒绝，而是进入每个拿不到的资源的等待队列，按优先级（大的先）、
// 再按到达顺序排。资源释放时沿队列找第一个整组资源都能拿到的等待者授予。
// 封路的资源不发放，等在上面的车被移出队列并标记需要重新规划。
//
// 这些函数直接改传入的路权表和等待队列，不依赖 ROS，便于单元测试。
// ---------------------------------------------------------------------------

struct RouteWaiter {
  std::string robot_id;
  std::string from_station;
  std::string to_station;
  int priority = 0;
  std::uint64_t sequence = 0;
  std::vector<std::string> resource_ids;
  // M3：本程目的地（可为空）与开始等待的时刻（秒，单调时钟），用于死锁解除与防饿死。
  std::string goal_station;
  double since_s = 0.0;
};

// M3 防饿死：等待过久的等待者把它所需的空闲资源暂扣下来（资源 → 暂扣者）。
// 暂扣不是占用，不写进路权表；只影响补授予、新申请和等待图。
struct RouteHold {
  std::string robot_id;
  int priority = 0;
};
using RouteHoldMap = std::unordered_map<std::string, RouteHold>;

// 资源 → 等待者（已按优先级降序、到达顺序升序排好）。
using RouteWaitQueueMap = std::unordered_map<std::string, std::vector<RouteWaiter>>;

struct RouteSegmentRequest {
  std::string robot_id;
  std::string from_station;
  std::string to_station;
  std::vector<std::string> resource_ids;
  int priority = 0;
  // false：整条路径一次锁完，拿不到就拒绝（whole_route 对照组），不进队列。
  bool allow_queue = true;
  // M3：本程目的地（可为空）与当前时刻（秒，单调时钟）。
  std::string goal_station;
  double now_s = 0.0;
};

struct RouteSegmentDecision {
  bool granted = false;
  bool queued = false;
  // 这次申请是新进队列（false = 已在队列里的重复申请，保留原排位）。
  bool newly_queued = false;
  // 被封路挡住：不授予也不排队，申请方应重新规划。
  bool replan_required = false;
  std::vector<std::string> resource_ids;
  std::vector<std::uint64_t> resource_revisions;
  std::vector<std::string> blocking_resource_ids;
  std::vector<std::string> blocking_owner_ids;
  std::string message;
};

struct RouteGrant {
  std::string robot_id;
  std::string from_station;
  std::string to_station;
  std::vector<std::string> resource_ids;
  std::uint64_t service_epoch = 0;
  std::vector<std::uint64_t> resource_revisions;
};

struct RouteSegmentReleaseDecision {
  bool invalid_expected = false;
  std::vector<std::string> released_resource_ids;
  std::vector<RouteGrant> granted;
  std::string message;
  bool release_gate_denied = false;
};

enum class RouteReleaseGateResult { kAllow, kDeny };

// 有实际可释放的资源时调用一次。回调只读核验，拒绝时整组候选均保留。
using RouteReleaseGate = std::function<RouteReleaseGateResult(
    const std::string& robot_id, const std::vector<std::string>& candidate_resource_ids)>;

struct RobotEnvelopeSample {
  InflatedFootprint footprint{};
  double stamp_s = 0.0;
  bool clock_valid = false;
};
using ConflictPolygonMap = std::unordered_map<std::string, ConflictPolygon>;
using RobotEnvelopeProvider = std::function<std::optional<RobotEnvelopeSample>(
    const std::string& robot_id)>;

// 构造可选的二维扫掠包络释放校验门控：对配置了冲突多边形的候选资源，
// 核验车辆当前新鲜位姿下的膨胀足迹与冲突多边形经 SAT 证明严格无交集。
RouteReleaseGate MakeSweptEnvelopeReleaseGate(
    const ConflictPolygonMap& conflict_polygons, RobotEnvelopeProvider envelope_provider,
    double now_s, double max_pose_age_s);

std::string RouteLockId(const std::string& from, const std::string& to);
std::string RouteNodeLockId(const std::string& station_id);
std::optional<std::pair<std::string, std::string>> ParseRouteLock(
    const std::string& resource_id);
bool IsTrafficBlockOwner(const std::string& owner_id);
std::string TrafficBlockOwnerId(const std::string& reason);
TrafficReservationDecision PlanTrafficBlock(
    const TrafficBlockRequest& request, const RouteLockMap& route_locks);
TrafficReservationDecision PlanTrafficUnblock(
    const std::string& from_station, const std::string& to_station,
    const RouteLockMap& route_locks);
TrafficClearDecision PlanTrafficReservationClear(
    const std::string& resource_id, const RouteLockMap& route_locks);
struct TrafficClearImpact {
  TrafficClearDecision decision;
  std::vector<std::string> resource_ids;
  std::vector<std::string> resume_robot_ids;

  bool Matches(const std::string& owner_id,
               const std::vector<std::string>& expected_resources,
               const std::vector<std::string>& expected_resume_robots) const;
};

std::vector<std::string> PausedGroupMembers(
    const std::unordered_map<std::string, std::string>& paused_group_of,
    const std::string& robot_id);
TrafficClearImpact PlanTrafficClearImpact(
    const std::string& resource_id, const RouteLockMap& route_locks,
    const std::unordered_map<std::string, std::string>& paused_group_of);
void ApplyTrafficClearImpact(
    const TrafficClearImpact& impact, RouteLockMap& route_locks,
    RouteLockReservationMap& route_locks_by_mission,
    RouteLockRevisionMap* route_lock_revisions = nullptr);

// 死锁检测（M3 起为等待图找环）见 traffic_deadlock.hpp。
std::vector<std::string> BuildRouteLockIds(
    const std::vector<std::string>& station_path, bool include_intersection_locks);
bool ReserveRouteLocksForMission(
    RouteLockMap& route_locks, RouteLockReservationMap& route_locks_by_mission,
    const std::string& mission_id, const std::vector<std::string>& route_lock_ids,
    std::string* message);
// M3：以 owner_id（执行车辆号）占用，按 mission_id 记录这张工单锁了哪些资源。
// 已归 owner_id 所有的资源不算冲突（同一辆车的多张工单可以共用）。
bool ReserveRouteLocksForMission(
    RouteLockMap& route_locks, RouteLockReservationMap& route_locks_by_mission,
    const std::string& mission_id, const std::string& owner_id,
    const std::vector<std::string>& route_lock_ids, std::string* message,
    RouteLockRevisionMap* route_lock_revisions = nullptr, std::uint64_t* next_revision = nullptr);
// 释放一张工单锁的资源：只放掉仍归它的占用者所有、且不被同一占用者其他工单引用的资源。
// 占用者就是任务号（旧调用）时，另外清掉该任务号占着的全部残留资源。
bool ReleaseRouteLocksForMission(
    RouteLockMap& route_locks, RouteLockReservationMap& route_locks_by_mission,
    const std::string& mission_id, RouteLockRevisionMap* route_lock_revisions = nullptr);

// 一段路（from → to）要申请的资源：路段锁 + 下一个路口锁（可关）。
// from 为空表示“直接去 to”（起点未知），只申请路口 to。
std::vector<std::string> BuildRouteSegmentResourceIds(
    const std::string& from_station, const std::string& to_station,
    bool include_intersection_locks);

// 整条路径要申请的资源：路径上的全部路段 + 除起点外的全部路口（起点路口车已持有）。
// whole_route 对照组按这个一次申请。
std::vector<std::string> BuildRoutePathResourceIds(
    const std::vector<std::string>& station_path, bool include_intersection_locks);

// 申请一段路。整组资源都空闲或已归该车所有 → 授予并锁上；否则按 allow_queue 排队或拒绝。
// 同一辆车同一时刻只等一组资源：新申请会替换它先前的等待。
// *next_sequence 用来给新等待者编号，调用后加一。
// holds 非空时，被暂扣给其他车（且暂扣者优先级不低于本次申请）的空闲资源也算阻塞，
// 阻塞占用者记为暂扣者。
RouteSegmentDecision PlanRouteSegmentRequest(
    const RouteSegmentRequest& request, RouteLockMap& route_locks,
    RouteWaitQueueMap& wait_queues, std::uint64_t* next_sequence,
    const RouteHoldMap* holds = nullptr,
    RouteLockRevisionMap* route_lock_revisions = nullptr,
    std::uint64_t* next_revision = nullptr);

// M3 补授予选项：防饿死与兜底暂停。
struct RouteWaitGrantOptions {
  double now_s = 0.0;
  // 等待超过这么多秒的等待者暂扣它所需的空闲资源；<= 0 关闭防饿死。
  double starvation_s = 0.0;
  // 被兜底暂停的车：不授予，也不暂扣。
  const std::unordered_set<std::string>* frozen_robot_ids = nullptr;
};

// 释放该车持有的资源（resource_ids 为空 = 全部）。等在这些资源上的车按优先级、
// 到达顺序依次尝试授予，整组资源拿不齐的跳过（可能授予多辆车）。
RouteSegmentReleaseDecision PlanRouteSegmentRelease(
    const std::string& robot_id, const std::vector<std::string>& resource_ids,
    RouteLockMap& route_locks, RouteWaitQueueMap& wait_queues,
    const RouteWaitGrantOptions& grant_options = {}, RouteHoldMap* holds = nullptr,
    const RouteReleaseGate& release_gate = {});

RouteSegmentReleaseDecision PlanRouteSegmentRelease(
    const std::string& robot_id, const std::vector<std::string>& resource_ids,
    std::uint64_t expected_service_epoch, const std::vector<std::uint64_t>& expected_revisions,
    std::uint64_t current_service_epoch, RouteLockMap& route_locks,
    RouteWaitQueueMap& wait_queues, RouteLockRevisionMap* route_lock_revisions = nullptr,
    std::uint64_t* next_revision = nullptr,
    const RouteWaitGrantOptions& grant_options = {}, RouteHoldMap* holds = nullptr,
    const RouteReleaseGate& release_gate = {});

// 给等在 candidate_resource_ids 上的车（为空 = 全部等待者）按优先级、到达顺序依次
// 尝试授予，整组拿不齐的跳过。释放、解封、清除预约后以及定时兜底时调用。
std::vector<RouteGrant> PlanRouteWaitGrants(
    const std::vector<std::string>& candidate_resource_ids, RouteLockMap& route_locks,
    RouteWaitQueueMap& wait_queues);

// 同上，另按 options 处理暂扣与暂停。所有等待者按优先级、到达顺序依次过一遍：
// 候选等待者（等在 candidate_resource_ids 上的，为空 = 全部）整组拿得齐、且不撞上
// 别人的暂扣就授予；拿不齐而又等待过久的，把它所需的空闲资源暂扣给它。
// 本次算出的暂扣表写入 *holds（替换原内容）。
std::vector<RouteGrant> PlanRouteWaitGrants(
    const std::vector<std::string>& candidate_resource_ids, RouteLockMap& route_locks,
    RouteWaitQueueMap& wait_queues, const RouteWaitGrantOptions& options, RouteHoldMap* holds,
    RouteLockRevisionMap* route_lock_revisions = nullptr,
    std::uint64_t* next_revision = nullptr, std::uint64_t service_epoch = 0);

// 撤掉一辆车的全部等待（取消任务时用）。返回撤掉的等待者（若有）。
std::optional<RouteWaiter> WithdrawRouteWaits(
    const std::string& robot_id, RouteWaitQueueMap& wait_queues);

// 封路后：所申请的那组资源含该路段的等待车全部移出队列（按优先级、到达顺序返回），由调用方通知它们重新规划。
std::vector<RouteWaiter> PlanRouteBlockWaiterReplan(
    const std::string& resource_id, RouteWaitQueueMap& wait_queues);

// 一辆车当前等待的那组资源（没有则 nullopt）。
std::optional<RouteWaiter> FindRouteWaiter(
    const std::string& robot_id, const RouteWaitQueueMap& wait_queues);

// 该车持有的全部资源（排序后）。
std::vector<std::string> RouteResourcesOwnedBy(
    const std::string& robot_id, const RouteLockMap& route_locks);

}  // namespace robot_tasks
