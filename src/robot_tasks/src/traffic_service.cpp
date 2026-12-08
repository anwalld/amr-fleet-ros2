#include "robot_tasks/traffic_service.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>
#include <optional>
#include <set>
#include <sstream>

#include "robot_tasks/sanitize_id.hpp"
#include "robot_tasks/station_catalog.hpp"
#include "robot_tasks/traffic_deadlock.hpp"
#include "robot_tasks/traffic_reservation.hpp"

namespace robot_tasks {
namespace {
constexpr auto kRecoveryRequired = "traffic reservations require restart reconciliation";
constexpr auto kUnreconciledBlocked = "route reservation is unreconciled after restart";

std::optional<TrafficWalSnapshot> BuildWalSnapshot(
    const TrafficRouteState& state, const std::uint64_t service_epoch, std::string* error) {
  if (service_epoch == 0U) {
    if (error != nullptr) {
      *error = "traffic service epoch must be non-zero";
    }
    return std::nullopt;
  }
  TrafficWalSnapshot snapshot;
  snapshot.service_epoch = service_epoch;
  for (const auto& [resource_id, owner_id] : state.route_locks) {
    if (state.manual_route_blocks.count(resource_id) != 0U) {
      continue;
    }
    if (resource_id.empty() || owner_id.empty() || IsTrafficBlockOwner(owner_id)) {
      if (error != nullptr) {
        *error = "invalid persisted route lock entry for " + resource_id;
      }
      return std::nullopt;
    }
    const auto rev_it = state.route_lock_revisions.find(resource_id);
    if (rev_it == state.route_lock_revisions.end() || rev_it->second == 0U ||
        rev_it->second > state.next_route_lock_revision) {
      if (error != nullptr) {
        *error = "invalid route lock revision for " + resource_id;
      }
      return std::nullopt;
    }
    snapshot.resources.emplace(resource_id, TrafficWalOccupancy{owner_id, rev_it->second});
  }
  return snapshot;
}

bool SnapshotsEqual(const TrafficWalSnapshot& lhs, const TrafficWalSnapshot& rhs) {
  if (lhs.service_epoch != rhs.service_epoch || lhs.resources.size() != rhs.resources.size()) {
    return false;
  }
  auto it_l = lhs.resources.begin();
  auto it_r = rhs.resources.begin();
  while (it_l != lhs.resources.end()) {
    if (it_l->first != it_r->first || it_l->second.owner_id != it_r->second.owner_id ||
        it_l->second.revision != it_r->second.revision) {
      return false;
    }
    ++it_l;
    ++it_r;
  }
  return true;
}

void PruneActiveBackoffReservations(TrafficRouteState& state) {
  for (auto it = state.active_backoff_reservations.begin();
       it != state.active_backoff_reservations.end();) {
    const std::string& robot_id = it->first;
    auto& reserved = it->second;
    reserved.erase(
        std::remove_if(reserved.begin(), reserved.end(),
                       [&](const std::string& res_id) {
                         const auto lock_it = state.route_locks.find(res_id);
                         return lock_it == state.route_locks.end() ||
                                lock_it->second != robot_id;
                       }),
        reserved.end());
    if (reserved.empty()) {
      it = state.active_backoff_reservations.erase(it);
    } else {
      ++it;
    }
  }
}
}  // namespace

TrafficService::TrafficService(
    rclcpp::Node* node, MissionContext& context, const bool recovery_required)
    : node_(node), context_(context), recovery_required_(recovery_required) {
  const auto persistence_dir =
      node_->declare_parameter<std::string>("traffic_persistence_dir", "");
  if (!persistence_dir.empty()) {
    wal_ = std::make_unique<TrafficWalStore>(persistence_dir);
    const auto recovered = wal_->Recover();
    if (recovered.status == TrafficWalStatus::Persisted && recovered.snapshot.has_value()) {
      context_.route_locks.clear();
      context_.route_lock_revisions.clear();
      context_.route_locks_by_mission.clear();
      context_.manual_route_blocks.clear();
      context_.route_wait_queues.clear();
      context_.route_holds.clear();
      context_.whole_route_retry_waits.clear();
      context_.traffic_service_epoch = recovered.snapshot->service_epoch;
      std::uint64_t max_revision = 0U;
      bool valid = context_.traffic_service_epoch != 0U;
      for (const auto& [resource_id, occupancy] : recovered.snapshot->resources) {
        if (resource_id.empty() || occupancy.owner_id.empty() ||
            IsTrafficBlockOwner(occupancy.owner_id) || occupancy.revision == 0U) {
          valid = false;
          break;
        }
        context_.route_locks.emplace(resource_id, occupancy.owner_id);
        context_.route_lock_revisions.emplace(resource_id, occupancy.revision);
        unreconciled_resource_ids_.insert(resource_id);
        max_revision = std::max(max_revision, occupancy.revision);
      }
      if (!valid) {
        context_.route_locks.clear();
        context_.route_lock_revisions.clear();
        unreconciled_resource_ids_.clear();
        context_.traffic_service_epoch = 0U;
        LatchPersistenceFailure("recovered traffic snapshot contains invalid occupancy");
      } else {
        context_.next_route_lock_revision =
            std::max(context_.next_route_lock_revision, max_revision);
      }
    } else {
      context_.traffic_service_epoch = 0U;
      LatchPersistenceFailure(
          recovered.reason.empty() ? "traffic persistence recovery failed" : recovered.reason);
    }
  } else if (context_.traffic_service_epoch == 0U) {
    context_.traffic_service_epoch = GenerateTrafficServiceEpoch();
  }
  v2_block_station_route_srv_ =
      node_->create_service<robot_interfaces_mission::srv::BlockStationRoute>(
          "/v2/block_station_route",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::BlockStationRoute::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::BlockStationRoute::Response>
                  response) { BlockStationRoute(request, response); });
  v2_unblock_station_route_srv_ =
      node_->create_service<robot_interfaces_mission::srv::UnblockStationRoute>(
          "/v2/unblock_station_route",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::UnblockStationRoute::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::UnblockStationRoute::Response>
                  response) { UnblockStationRoute(request, response); });
  v2_list_traffic_reservations_srv_ =
      node_->create_service<robot_interfaces_mission::srv::ListTrafficReservations>(
          "/v2/list_traffic_reservations",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::ListTrafficReservations::Request>,
              std::shared_ptr<
                  robot_interfaces_mission::srv::ListTrafficReservations::Response>
                  response) { ListTrafficReservations(response); });
  v2_clear_traffic_reservation_srv_ =
      node_->create_service<robot_interfaces_mission::srv::ClearTrafficReservation>(
          "/v2/clear_traffic_reservation",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::ClearTrafficReservation::Request>
                  request,
              std::shared_ptr<
                  robot_interfaces_mission::srv::ClearTrafficReservation::Response>
                  response) { ClearTrafficReservation(request, response); });
  using Preview = robot_interfaces_mission::srv::PreviewTrafficReservationClear;
  preview_traffic_clear_srv_ = node_->create_service<Preview>(
      "/v2/preview_traffic_reservation_clear",
      [this](const Preview::Request::SharedPtr request,
             Preview::Response::SharedPtr response) {
        auto impact = PlanTrafficClearImpact(
            request->resource_id, context_.route_locks, paused_group_of_);
        response->found = impact.decision.success;
        response->owner_id = std::move(impact.decision.owner_id);
        response->message = std::move(impact.decision.message);
        response->resource_ids = std::move(impact.resource_ids);
        response->resume_robot_ids = std::move(impact.resume_robot_ids);
      });
  using ConditionalClear = robot_interfaces_mission::srv::ClearTrafficReservationIfMatches;
  conditional_traffic_clear_srv_ = node_->create_service<ConditionalClear>(
      "/v2/clear_traffic_reservation_if_matches",
      [this](const ConditionalClear::Request::SharedPtr request,
             ConditionalClear::Response::SharedPtr response) {
        if (request->resource_id.empty() || request->expected_owner_id.empty()) {
          response->result = ConditionalClear::Response::ERROR;
          response->message = "resource_id and expected_owner_id are required";
          return;
        }
        if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
          response->result = ConditionalClear::Response::ERROR;
          response->message = blocked;
          return;
        }
        const auto impact = PlanTrafficClearImpact(
            request->resource_id, context_.route_locks, paused_group_of_);
        if (!impact.Matches(request->expected_owner_id, request->expected_resource_ids,
                            request->expected_resume_robot_ids)) {
          response->result = ConditionalClear::Response::CONFLICT;
          response->message = "reservation or clear impact changed; preview again";
          return;
        }
        if (PersistenceEnabled() && ClearTouchesUnreconciled(impact)) {
          response->result = ConditionalClear::Response::ERROR;
          response->message = kUnreconciledBlocked;
          return;
        }
        auto candidate = MakeCandidate();
        auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
        ApplyTrafficClearImpact(
            impact, state.route_locks, state.route_locks_by_mission,
            &state.route_lock_revisions);
        for (const auto& id : impact.resource_ids) {
          state.manual_route_blocks.erase(id);
        }
        PruneActiveBackoffReservations(state);
        const auto granted = PlanWaitGrants(state, {}, impact.resume_robot_ids);
        std::string commit_error;
        if (!CommitCandidate(candidate, !granted.empty(), &commit_error)) {
          response->result = ConditionalClear::Response::ERROR;
          response->message = commit_error;
          return;
        }
        UnfreezePausedRobots(impact.resume_robot_ids);
        for (const auto& grant : granted) {
          NotifyGrant("granted", grant);
        }
        response->result = ConditionalClear::Response::SUCCESS;
        response->message = impact.decision.message;
      });
  using PreviewV3 = robot_interfaces_mission::srv::PreviewTrafficReservationClearV3;
  preview_traffic_clear_v3_srv_ = node_->create_service<PreviewV3>(
      "/v3/preview_traffic_reservation_clear",
      [this](const PreviewV3::Request::SharedPtr request,
             PreviewV3::Response::SharedPtr response) {
        response->service_epoch = context_.traffic_service_epoch;
        if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
          response->found = false;
          response->message = blocked;
          return;
        }
        auto impact = PlanTrafficClearImpact(
            request->resource_id, context_.route_locks, paused_group_of_);
        response->found = impact.decision.success;
        response->owner_id = std::move(impact.decision.owner_id);
        response->message = std::move(impact.decision.message);
        response->resource_ids = std::move(impact.resource_ids);
        response->resume_robot_ids = std::move(impact.resume_robot_ids);
        response->resource_revisions.reserve(response->resource_ids.size());
        for (const auto& id : response->resource_ids) {
          const auto rev_it = context_.route_lock_revisions.find(id);
          response->resource_revisions.push_back(
              rev_it != context_.route_lock_revisions.end() ? rev_it->second : 0U);
          if (unreconciled_resource_ids_.count(id) != 0U) {
            response->unreconciled_resource_ids.push_back(id);
          }
        }
      });
  using ConditionalClearV3 = robot_interfaces_mission::srv::ClearTrafficReservationIfMatchesV3;
  conditional_traffic_clear_v3_srv_ = node_->create_service<ConditionalClearV3>(
      "/v3/clear_traffic_reservation_if_matches",
      [this](const ConditionalClearV3::Request::SharedPtr request,
             ConditionalClearV3::Response::SharedPtr response) {
        if (request->resource_id.empty() || request->expected_owner_id.empty() ||
            request->expected_service_epoch == 0U || request->verification_reason.empty() ||
            request->expected_resource_ids.empty() ||
            request->expected_resource_ids.size() != request->expected_resource_revisions.size()) {
          response->result = ConditionalClearV3::Response::ERROR;
          response->message =
              "resource_id, expected_service_epoch, expected_owner_id, matching "
              "expected_resource_ids/revisions, and verification_reason are required";
          return;
        }
        std::unordered_map<std::string, std::uint64_t> expected_revs;
        expected_revs.reserve(request->expected_resource_ids.size());
        for (std::size_t i = 0; i < request->expected_resource_ids.size(); ++i) {
          if (!expected_revs
                   .emplace(request->expected_resource_ids[i],
                            request->expected_resource_revisions[i])
                   .second) {
            response->result = ConditionalClearV3::Response::ERROR;
            response->message = "duplicate resource_id in expected_resource_ids";
            return;
          }
        }
        if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
          response->result = ConditionalClearV3::Response::ERROR;
          response->message = blocked;
          return;
        }
        if (request->expected_service_epoch != context_.traffic_service_epoch) {
          response->result = ConditionalClearV3::Response::CONFLICT;
          response->message = "service_epoch changed; preview again";
          return;
        }
        const auto impact = PlanTrafficClearImpact(
            request->resource_id, context_.route_locks, paused_group_of_);
        if (!impact.Matches(request->expected_owner_id, request->expected_resource_ids,
                            request->expected_resume_robot_ids)) {
          response->result = ConditionalClearV3::Response::CONFLICT;
          response->message = "reservation or clear impact changed; preview again";
          return;
        }
        for (const auto& id : impact.resource_ids) {
          const auto exp_it = expected_revs.find(id);
          const auto cur_it = context_.route_lock_revisions.find(id);
          const std::uint64_t current_rev =
              cur_it != context_.route_lock_revisions.end() ? cur_it->second : 0U;
          if (exp_it == expected_revs.end() || exp_it->second != current_rev) {
            response->result = ConditionalClearV3::Response::CONFLICT;
            response->message = "resource revision changed; preview again";
            return;
          }
        }
        auto candidate = MakeCandidate();
        auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
        if (state.next_route_lock_revision == std::numeric_limits<std::uint64_t>::max()) {
          response->result = ConditionalClearV3::Response::ERROR;
          response->message = "route lock revision exhausted";
          return;
        }
        ApplyTrafficClearImpact(
            impact, state.route_locks, state.route_locks_by_mission,
            &state.route_lock_revisions);
        std::unordered_set<std::string> cleared_ids(
            impact.resource_ids.begin(), impact.resource_ids.end());
        for (const auto& id : impact.resource_ids) {
          state.manual_route_blocks.erase(id);
        }
        PruneActiveBackoffReservations(state);
        ++state.next_route_lock_revision;
        const auto granted = PlanWaitGrants(state, {}, impact.resume_robot_ids, cleared_ids);
        std::string commit_error;
        if (!CommitCandidate(candidate, !granted.empty(), &commit_error)) {
          response->result = ConditionalClearV3::Response::ERROR;
          response->message = commit_error;
          return;
        }
        for (const auto& id : cleared_ids) {
          unreconciled_resource_ids_.erase(id);
        }
        UnfreezePausedRobots(impact.resume_robot_ids);
        for (const auto& grant : granted) {
          NotifyGrant("granted", grant);
        }
        RCLCPP_WARN(
            node_->get_logger(),
            "traffic /v3 clear committed: epoch=%llu owner=%s resources=%zu operator=%s reason=%s",
            static_cast<unsigned long long>(context_.traffic_service_epoch),
            impact.decision.owner_id.c_str(), impact.resource_ids.size(),
            request->operator_id.empty() ? "-" : request->operator_id.c_str(),
            request->verification_reason.c_str());
        response->result = ConditionalClearV3::Response::SUCCESS;
        response->message = impact.decision.message;
      });
  v2_detect_traffic_deadlock_srv_ =
      node_->create_service<robot_interfaces_mission::srv::DetectTrafficDeadlock>(
          "/v2/detect_traffic_deadlock",
          [this](
              const std::shared_ptr<
                  robot_interfaces_mission::srv::DetectTrafficDeadlock::Request>,
              std::shared_ptr<robot_interfaces_mission::srv::DetectTrafficDeadlock::Response>
                  response) { DetectTrafficDeadlock(response); });
  v2_request_route_segment_srv_ =
      node_->create_service<robot_interfaces_mission::srv::RequestRouteSegment>(
          "/v2/request_route_segment",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::RequestRouteSegment::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::RequestRouteSegment::Response>
                  response) { RequestRouteSegmentService(request, response); });
  v2_release_route_segment_srv_ =
      node_->create_service<robot_interfaces_mission::srv::ReleaseRouteSegment>(
          "/v2/release_route_segment",
          [this](
              const std::shared_ptr<robot_interfaces_mission::srv::ReleaseRouteSegment::Request>
                  request,
              std::shared_ptr<robot_interfaces_mission::srv::ReleaseRouteSegment::Response>
                  response) { ReleaseRouteSegmentService(request, response); });
  traffic_state_pub_ =
      node_->create_publisher<robot_interfaces_mission::msg::TrafficState>("/traffic/state", 10);
  traffic_grant_pub_ = node_->create_publisher<robot_interfaces_mission::msg::TrafficGrant>(
      "/traffic/grants", rclcpp::QoS(50).reliable());
  traffic_yield_pub_ = node_->create_publisher<robot_interfaces_mission::msg::TrafficYield>(
      "/traffic/yield", rclcpp::QoS(50).reliable());

  // M3 参数。
  wait_starvation_s_ = node_->declare_parameter<double>("traffic_wait_starvation_s", 20.0);
  whole_route_wait_ttl_s_ =
      node_->declare_parameter<double>("traffic_whole_route_wait_ttl_s", 6.0);
  std::istringstream homes(node_->declare_parameter<std::string>("traffic_yield_home_stations", ""));
  std::string home;
  for (std::size_t robot = 1; std::getline(homes, home, ','); ++robot) {
    if (home.empty()) continue;
    const auto [owner, inserted] = yield_home_owners_.emplace(home, "robot_" + std::to_string(robot));
    if (!inserted) owner->second.clear();  // Shared home: no exclusive owner for preference.
  }
  yield_hold_s_ = node_->declare_parameter<double>("traffic_yield_hold_s", 5.0);
  yield_timeout_s_ = node_->declare_parameter<double>("traffic_yield_timeout_s", 10.0);
  deadlock_resolution_enabled_ =
      node_->declare_parameter<bool>("traffic_deadlock_resolution_enabled", true);
  envelope_max_pose_age_s_ =
      node_->declare_parameter<double>("traffic_envelope_max_pose_age_s", 1.0);
  const bool swept_envelope_enabled =
      node_->declare_parameter<bool>("traffic_swept_envelope_enabled", false);
  const double conflict_node_half_extent_m =
      node_->declare_parameter<double>("traffic_conflict_node_half_extent_m", 0.45);
  const double conflict_edge_half_width_m =
      node_->declare_parameter<double>("traffic_conflict_edge_half_width_m", 0.45);
  if (swept_envelope_enabled && !context_.station_file.empty()) {
    const auto catalog = LoadStationCatalog(context_.station_file);
    if (catalog.has_value()) {
      conflict_polygons_ = BuildConflictPolygonsFromCatalog(
          *catalog, conflict_node_half_extent_m, conflict_edge_half_width_m);
      RCLCPP_INFO(
          node_->get_logger(),
          "traffic swept envelope gate enabled: loaded %zu conflict polygons from %s",
          conflict_polygons_.size(), context_.station_file.c_str());
    } else {
      RCLCPP_WARN(
          node_->get_logger(),
          "traffic swept envelope gate enabled but failed to load station catalog: %s",
          context_.station_file.c_str());
    }
  }
  RCLCPP_INFO(
      node_->get_logger(),
      "traffic deadlock: resolution=%s starvation=%.1fs whole_route_wait_ttl=%.1fs "
      "yield_hold=%.1fs yield_timeout=%.1fs",
      deadlock_resolution_enabled_ ? "on" : "off", wait_starvation_s_, whole_route_wait_ttl_s_,
      yield_hold_s_, yield_timeout_s_);

  // 1 Hz：兜底补授予（资源可能被任务清理等途径删掉）、全量死锁检测，并发布交通状态。
  traffic_timer_ = node_->create_wall_timer(std::chrono::seconds(1), [this]() {
    GrantWaiters({});
    RunDeadlockCheck();
    PublishTrafficState();
  });
}

double TrafficService::NowSeconds() const {
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

void TrafficService::SetConflictPolygons(ConflictPolygonMap polygons) {
  conflict_polygons_ = std::move(polygons);
}

void TrafficService::SetEnvelopeProvider(RobotEnvelopeProvider provider) {
  envelope_provider_ = std::move(provider);
}

void TrafficService::UpdateRobotEnvelopeSample(
    const std::string& robot_id, const RobotEnvelopeSample& sample) {
  const auto sanitized = SanitizeId(robot_id);
  if (sanitized.empty()) {
    return;
  }
  robot_envelope_samples_[sanitized] = sample;
}

void TrafficService::ClearRobotEnvelopeSample(const std::string& robot_id) {
  robot_envelope_samples_.erase(SanitizeId(robot_id));
}

void TrafficService::SetEnvelopeMaxPoseAgeSeconds(const double max_pose_age_s) {
  envelope_max_pose_age_s_ = max_pose_age_s;
}

ConflictPolygonMap TrafficService::BuildConflictPolygonsFromCatalog(
    const StationCatalog& catalog, const double node_half_extent_m,
    const double edge_half_width_m) {
  ConflictPolygonMap polygons;
  const double node_h = std::max(0.05, std::isfinite(node_half_extent_m) ? node_half_extent_m : 0.45);
  const double edge_w = std::max(0.05, std::isfinite(edge_half_width_m) ? edge_half_width_m : 0.45);

  for (const auto& station : catalog.stations) {
    if (station.id.empty() || !std::isfinite(station.x) || !std::isfinite(station.y)) {
      continue;
    }
    polygons[RouteNodeLockId(station.id)] = ConflictPolygon{
        {station.x - node_h, station.y - node_h},
        {station.x + node_h, station.y - node_h},
        {station.x + node_h, station.y + node_h},
        {station.x - node_h, station.y + node_h},
    };
  }

  for (const auto& edge : catalog.edges) {
    const auto* from = FindStation(catalog, edge.from);
    const auto* to = FindStation(catalog, edge.to);
    if (from == nullptr || to == nullptr || !std::isfinite(from->x) || !std::isfinite(from->y) ||
        !std::isfinite(to->x) || !std::isfinite(to->y)) {
      continue;
    }
    const std::string resource_id = RouteLockId(edge.from, edge.to);
    const double dx = to->x - from->x;
    const double dy = to->y - from->y;
    const double len = std::hypot(dx, dy);
    if (len > 1e-6) {
      const double nx = -dy / len;
      const double ny = dx / len;
      polygons[resource_id] = ConflictPolygon{
          {from->x - nx * edge_w, from->y - ny * edge_w},
          {to->x - nx * edge_w, to->y - ny * edge_w},
          {to->x + nx * edge_w, to->y + ny * edge_w},
          {from->x + nx * edge_w, from->y + ny * edge_w},
      };
    } else {
      polygons[resource_id] = ConflictPolygon{
          {from->x - edge_w, from->y - edge_w},
          {from->x + edge_w, from->y - edge_w},
          {from->x + edge_w, from->y + edge_w},
          {from->x - edge_w, from->y + edge_w},
      };
    }
  }
  return polygons;
}

InflatedFootprint TrafficService::BuildInflatedFootprint(
    const double x, const double y, const double yaw, const double half_length_m,
    const double half_width_m, const double rear_overhang_m, const double inflation_m) {
  const double safe_half_len = std::max(0.05, std::isfinite(half_length_m) ? half_length_m : 0.30);
  const double safe_half_wid = std::max(0.05, std::isfinite(half_width_m) ? half_width_m : 0.25);
  const double safe_rear = std::max(0.0, std::isfinite(rear_overhang_m) ? rear_overhang_m : 0.10);
  const double safe_inf = std::max(0.0, std::isfinite(inflation_m) ? inflation_m : 0.05);

  const double front = safe_half_len + safe_inf;
  const double rear = safe_half_len + safe_rear + safe_inf;
  const double half_w = safe_half_wid + safe_inf;
  const double c = std::cos(yaw);
  const double s = std::sin(yaw);

  auto to_world = [&](const double lx, const double ly) -> EnvelopePoint2d {
    return EnvelopePoint2d{x + lx * c - ly * s, y + lx * s + ly * c};
  };
  return InflatedFootprint{
      to_world(front, -half_w),
      to_world(front, half_w),
      to_world(-rear, half_w),
      to_world(-rear, -half_w),
  };
}

std::optional<TrafficRouteState> TrafficService::MakeCandidate() const {
  if (!PersistenceEnabled()) {
    return std::nullopt;
  }
  return static_cast<const TrafficRouteState&>(context_);
}

void TrafficService::LatchPersistenceFailure(const std::string& reason) {
  if (persistence_failure_.empty()) {
    persistence_failure_ = reason.empty() ? "traffic persistence failed" : reason;
    RCLCPP_ERROR(
        node_->get_logger(), "traffic persistence fail-closed: %s",
        persistence_failure_.c_str());
  }
}

std::string TrafficService::GrantBlockReason() const {
  if (recovery_required_) {
    return kRecoveryRequired;
  }
  if (!persistence_failure_.empty()) {
    return "traffic persistence fail-closed: " + persistence_failure_;
  }
  return {};
}

bool TrafficService::TouchesUnreconciled(const std::vector<std::string>& resource_ids) const {
  if (unreconciled_resource_ids_.empty()) {
    return false;
  }
  return std::any_of(resource_ids.begin(), resource_ids.end(), [this](const std::string& id) {
    return unreconciled_resource_ids_.count(id) != 0U;
  });
}

bool TrafficService::ClearTouchesUnreconciled(const TrafficClearImpact& impact) const {
  if (unreconciled_resource_ids_.empty()) {
    return false;
  }
  if (!impact.decision.resource_id.empty() &&
      unreconciled_resource_ids_.count(impact.decision.resource_id) != 0U) {
    return true;
  }
  if (TouchesUnreconciled(impact.resource_ids)) {
    return true;
  }
  std::unordered_set<std::string> affected_owners(
      impact.resume_robot_ids.begin(), impact.resume_robot_ids.end());
  if (!impact.decision.owner_id.empty()) {
    affected_owners.insert(impact.decision.owner_id);
  }
  if (affected_owners.empty()) {
    return false;
  }
  for (const auto& resource_id : unreconciled_resource_ids_) {
    const auto it = context_.route_locks.find(resource_id);
    if (it != context_.route_locks.end() && affected_owners.count(it->second) != 0U) {
      return true;
    }
  }
  return false;
}

std::unordered_set<std::string> TrafficService::GrantExclusions(
    const TrafficRouteState& state, const std::vector<std::string>& resuming,
    const std::unordered_set<std::string>& cleared_unreconciled) const {
  std::unordered_set<std::string> excluded = frozen_robot_ids_;
  for (const auto& robot_id : resuming) {
    excluded.erase(robot_id);
  }
  if (!unreconciled_resource_ids_.empty()) {
    for (const auto& [resource_id, queue] : state.route_wait_queues) {
      (void)resource_id;
      for (const auto& waiter : queue) {
        const bool blocked_by_unreconciled = std::any_of(
            waiter.resource_ids.begin(), waiter.resource_ids.end(),
            [this, &cleared_unreconciled](const std::string& id) {
              return unreconciled_resource_ids_.count(id) != 0U &&
                     cleared_unreconciled.count(id) == 0U;
            });
        if (blocked_by_unreconciled) {
          excluded.insert(waiter.robot_id);
        }
      }
    }
  }
  return excluded;
}

std::vector<RouteGrant> TrafficService::PlanWaitGrants(
    TrafficRouteState& state, const std::vector<std::string>& candidate_resource_ids,
    const std::vector<std::string>& resuming,
    const std::unordered_set<std::string>& cleared_unreconciled) const {
  if (state.route_wait_queues.empty()) {
    state.route_holds.clear();
    return {};
  }
  const auto excluded = GrantExclusions(state, resuming, cleared_unreconciled);
  RouteWaitGrantOptions options;
  options.now_s = NowSeconds();
  options.starvation_s = wait_starvation_s_;
  options.frozen_robot_ids = &excluded;
  return robot_tasks::PlanRouteWaitGrants(
      candidate_resource_ids, state.route_locks, state.route_wait_queues, options,
      &state.route_holds, &state.route_lock_revisions, &state.next_route_lock_revision,
      context_.traffic_service_epoch);
}

bool TrafficService::CommitCandidate(
    std::optional<TrafficRouteState>& candidate, const bool granting, std::string* message) {
  if (!PersistenceEnabled()) {
    return true;
  }
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    if (message != nullptr) {
      *message = blocked;
    }
    return false;
  }
  if (!candidate.has_value()) {
    if (message != nullptr) {
      *message = "missing traffic state candidate";
    }
    return false;
  }
  if (candidate->next_route_lock_revision < context_.next_route_lock_revision) {
    LatchPersistenceFailure("route lock revision overflow or rollback detected");
    if (message != nullptr) {
      *message = GrantBlockReason();
    }
    return false;
  }
  std::string snapshot_error;
  const auto candidate_snapshot =
      BuildWalSnapshot(*candidate, context_.traffic_service_epoch, &snapshot_error);
  if (!candidate_snapshot.has_value()) {
    LatchPersistenceFailure(snapshot_error);
    if (message != nullptr) {
      *message = GrantBlockReason();
    }
    return false;
  }
  std::string current_error;
  const auto current_snapshot =
      BuildWalSnapshot(context_, context_.traffic_service_epoch, &current_error);
  const bool needs_write = granting || !current_snapshot.has_value() ||
                           !SnapshotsEqual(*candidate_snapshot, *current_snapshot);
  if (needs_write) {
    const auto result = wal_->Update(*candidate_snapshot);
    if (result.status != TrafficWalStatus::Persisted) {
      LatchPersistenceFailure(
          result.reason.empty() ? "traffic persistence update failed" : result.reason);
      if (message != nullptr) {
        *message = GrantBlockReason();
      }
      return false;
    }
  }
  static_cast<TrafficRouteState&>(context_) = std::move(*candidate);
  return true;
}

RouteSegmentDecision TrafficService::RequestRouteSegment(
    const std::string& robot_id, const std::string& from_station, const std::string& to_station,
    const int priority, const std::vector<std::string>& station_path,
    const std::string& goal_station) {
  RouteSegmentDecision decision;
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    decision.message = blocked;
    return decision;
  }
  if (frozen_robot_ids_.count(robot_id) != 0U) {
    decision.message = "robot " + robot_id +
                       " is paused by deadlock fallback; clear its reservation to resume";
    return decision;
  }
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    decision.message = "failed to load station catalog: " + context_.station_file;
    return decision;
  }
  std::vector<std::string> path = station_path;
  if (path.empty()) {
    if (robot_tasks::FindStation(*catalog, to_station) == nullptr) {
      decision.message = "unknown station in route segment request: " + to_station;
      return decision;
    }
    if (!from_station.empty() && from_station != to_station) {
      if (robot_tasks::FindStation(*catalog, from_station) == nullptr) {
        decision.message = "unknown station in route segment request: " + from_station;
        return decision;
      }
      const auto route = robot_tasks::FindRoutePath(*catalog, from_station, to_station);
      if (!route.has_value()) {
        decision.message =
            "no enabled station route: " + from_station + " -> " + to_station;
        return decision;
      }
      path = *route;
    }
  } else {
    for (std::size_t index = 0; index < path.size(); ++index) {
      if (robot_tasks::FindStation(*catalog, path[index]) == nullptr) {
        decision.message = "unknown station in route path: " + path[index];
        return decision;
      }
    }
  }

  std::string goal = goal_station;
  if (!goal.empty() && robot_tasks::FindStation(*catalog, goal) == nullptr) {
    goal.clear();  // 按为空处理，消息里说明
  }

  RouteSegmentRequest request;
  request.robot_id = robot_id;
  request.priority = priority;
  request.allow_queue = Rolling();
  request.goal_station = goal;
  request.now_s = NowSeconds();
  if (path.size() >= 2U) {
    request.from_station = path.front();
    request.to_station = path.back();
    request.resource_ids = path.size() == 2U
                               ? robot_tasks::BuildRouteSegmentResourceIds(
                                     path[0], path[1], context_.traffic_intersection_locks_enabled)
                               : robot_tasks::BuildRoutePathResourceIds(
                                     path, context_.traffic_intersection_locks_enabled);
  } else {
    // 只占一个路口（车停在 to 上，起点未知或就是 to）。
    request.from_station = from_station;
    request.to_station = to_station;
    request.resource_ids = robot_tasks::BuildRouteSegmentResourceIds(
        "", to_station, context_.traffic_intersection_locks_enabled);
  }

  if (!unreconciled_resource_ids_.empty()) {
    for (const auto& resource_id : request.resource_ids) {
      if (unreconciled_resource_ids_.count(resource_id) == 0U) {
        continue;
      }
      const auto it = context_.route_locks.find(resource_id);
      if (it != context_.route_locks.end() && it->second == robot_id) {
        decision.resource_ids = request.resource_ids;
        decision.blocking_resource_ids.push_back(resource_id);
        decision.blocking_owner_ids.push_back(it->second);
      }
    }
    if (!decision.blocking_resource_ids.empty()) {
      decision.message = kUnreconciledBlocked;
      return decision;
    }
  }

  auto candidate = MakeCandidate();
  auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
  decision = robot_tasks::PlanRouteSegmentRequest(
      request, state.route_locks, state.route_wait_queues,
      &state.next_route_wait_sequence, &state.route_holds,
      &state.route_lock_revisions, &state.next_route_lock_revision);
  std::string commit_error;
  if (!CommitCandidate(candidate, decision.granted, &commit_error)) {
    RouteSegmentDecision failed;
    failed.resource_ids = request.resource_ids;
    failed.message = commit_error;
    return failed;
  }
  if (goal != goal_station) {
    decision.message += " (unknown goal_station ignored: " + goal_station + ")";
  }
  bool check_deadlock = false;
  if (decision.granted) {
    ++grant_count_;
    context_.whole_route_retry_waits.erase(robot_id);
  } else if (decision.newly_queued) {
    ++queue_count_;
    check_deadlock = true;
  } else if (!Rolling() && !decision.replan_required && !decision.blocking_resource_ids.empty()) {
    // whole_route 被拒：记为重试等待，在有效期内计入等待图。
    auto& retry = context_.whole_route_retry_waits[robot_id];
    const bool fresh = retry.robot_id.empty() || retry.expires_s <= request.now_s ||
                       retry.blocking_resource_ids != decision.blocking_resource_ids;
    retry = WholeRouteRetryWait{
        robot_id, request.from_station, request.to_station, goal, priority,
        decision.blocking_resource_ids, request.now_s + whole_route_wait_ttl_s_};
    check_deadlock = fresh;
  }
  if (check_deadlock) {
    RunDeadlockCheck();
  }
  return decision;
}

RouteSegmentReleaseDecision TrafficService::ReleaseRouteSegment(
    const std::string& robot_id, const std::vector<std::string>& resource_ids,
    const std::uint64_t expected_epoch,
    const std::vector<std::uint64_t>& expected_revisions) {
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    RouteSegmentReleaseDecision decision;
    decision.invalid_expected = true;
    decision.message = blocked;
    return decision;
  }
  auto candidate = MakeCandidate();
  auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
  const auto excluded = GrantExclusions(state, {});
  const RouteWaitGrantOptions options{NowSeconds(), wait_starvation_s_, &excluded};
  RouteReleaseGate release_gate;
  std::string gate_deny_reason;
  const bool batch_release = resource_ids.empty();
  const auto backoff_it = state.active_backoff_reservations.find(robot_id);
  const bool protect_backoff_batch =
      batch_release && backoff_it != state.active_backoff_reservations.end() &&
      !backoff_it->second.empty();
  std::optional<RouteReleaseGate> sat_gate;
  if (!conflict_polygons_.empty()) {
    RobotEnvelopeProvider effective_provider = envelope_provider_;
    if (!effective_provider) {
      effective_provider = [this](const std::string& id) -> std::optional<RobotEnvelopeSample> {
        const auto it = robot_envelope_samples_.find(SanitizeId(id));
        if (it == robot_envelope_samples_.end()) {
          return std::nullopt;
        }
        return it->second;
      };
    }
    sat_gate = MakeSweptEnvelopeReleaseGate(
        conflict_polygons_, std::move(effective_provider), NowSeconds(),
        envelope_max_pose_age_s_);
  }
  if (!unreconciled_resource_ids_.empty() || protect_backoff_batch || sat_gate.has_value()) {
    release_gate = [this, protect_backoff_batch,
                    backoff_ids = protect_backoff_batch
                                      ? std::unordered_set<std::string>(
                                            backoff_it->second.begin(), backoff_it->second.end())
                                      : std::unordered_set<std::string>{},
                    sat_gate = std::move(sat_gate), &gate_deny_reason](
                       const std::string& gate_robot_id,
                       const std::vector<std::string>& candidate_ids) {
      if (TouchesUnreconciled(candidate_ids)) {
        gate_deny_reason = kUnreconciledBlocked;
        return RouteReleaseGateResult::kDeny;
      }
      if (protect_backoff_batch &&
          std::any_of(candidate_ids.begin(), candidate_ids.end(),
                      [&](const std::string& id) { return backoff_ids.count(id) != 0U; })) {
        gate_deny_reason = "release blocked: active backoff tail resources remain protected";
        return RouteReleaseGateResult::kDeny;
      }
      if (sat_gate.has_value() &&
          (*sat_gate)(gate_robot_id, candidate_ids) != RouteReleaseGateResult::kAllow) {
        gate_deny_reason = "release blocked by swept envelope conflict check";
        return RouteReleaseGateResult::kDeny;
      }
      return RouteReleaseGateResult::kAllow;
    };
  }
  auto decision = robot_tasks::PlanRouteSegmentRelease(
      robot_id, resource_ids, expected_epoch, expected_revisions, context_.traffic_service_epoch,
      state.route_locks, state.route_wait_queues, &state.route_lock_revisions,
      &state.next_route_lock_revision, options, &state.route_holds, release_gate);
  if (decision.invalid_expected || decision.release_gate_denied) {
    if (decision.release_gate_denied) {
      if (!gate_deny_reason.empty()) {
        decision.message = gate_deny_reason;
      } else if (decision.message.empty()) {
        decision.message = kUnreconciledBlocked;
      }
    }
    return decision;
  }
  if (!decision.released_resource_ids.empty()) {
    const auto active_it = state.active_backoff_reservations.find(robot_id);
    if (active_it != state.active_backoff_reservations.end()) {
      const std::unordered_set<std::string> released_set(
          decision.released_resource_ids.begin(), decision.released_resource_ids.end());
      auto& reserved = active_it->second;
      reserved.erase(
          std::remove_if(reserved.begin(), reserved.end(),
                         [&](const std::string& id) { return released_set.count(id) != 0U; }),
          reserved.end());
      if (reserved.empty()) {
        state.active_backoff_reservations.erase(active_it);
      }
    }
  }
  std::string commit_error;
  if (!CommitCandidate(candidate, !decision.granted.empty(), &commit_error)) {
    RouteSegmentReleaseDecision failed;
    failed.invalid_expected = true;
    failed.message = commit_error;
    return failed;
  }
  for (const auto& grant : decision.granted) {
    NotifyGrant("granted", grant);
  }
  HandlePeelingRelease(robot_id, decision.released_resource_ids);
  return decision;
}

RouteSegmentReleaseDecision TrafficService::ReleaseRouteSegment(
    const std::string& robot_id, const std::vector<std::string>& resource_ids) {
  return ReleaseRouteSegment(robot_id, resource_ids, 0U, {});
}

void TrafficService::WithdrawRouteWaits(const std::string& robot_id) {
  robot_tasks::WithdrawRouteWaits(robot_id, context_.route_wait_queues);
  context_.whole_route_retry_waits.erase(robot_id);
}

void TrafficService::GrantWaiters(const std::vector<std::string>& candidate_resource_ids) {
  if (!GrantBlockReason().empty()) {
    return;
  }
  if (context_.route_wait_queues.empty()) {
    context_.route_holds.clear();
    return;
  }
  auto candidate = MakeCandidate();
  auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
  const auto granted = PlanWaitGrants(state, candidate_resource_ids);
  if (!CommitCandidate(candidate, !granted.empty())) {
    return;
  }
  for (const auto& grant : granted) {
    NotifyGrant("granted", grant);
  }
}

void TrafficService::NotifyGrant(const std::string& event, const RouteGrant& grant) {
  if (event == "granted") {
    ++grant_count_;
  }
  robot_interfaces_mission::msg::TrafficGrant msg;
  msg.stamp = node_->now();
  msg.event = event;
  msg.robot_id = grant.robot_id;
  msg.from_station = grant.from_station;
  msg.to_station = grant.to_station;
  msg.resource_ids = grant.resource_ids;
  msg.service_epoch = context_.traffic_service_epoch;
  if (event == "granted") {
    msg.resource_revisions = grant.resource_revisions;
  }
  traffic_grant_pub_->publish(msg);
  RCLCPP_INFO(
      node_->get_logger(), "traffic %s: %s %s -> %s", event.c_str(), grant.robot_id.c_str(),
      grant.from_station.c_str(), grant.to_station.c_str());
  if (grant_callback_) {
    grant_callback_(event, grant);
  }
}

void TrafficService::PublishTrafficState() {
  if (!GrantBlockReason().empty()) {
    return;
  }
  robot_interfaces_mission::msg::TrafficState msg;
  msg.stamp = node_->now();
  msg.mode = context_.traffic_reservation_mode;
  std::vector<std::pair<std::string, std::string>> locks(
      context_.route_locks.begin(), context_.route_locks.end());
  std::sort(locks.begin(), locks.end());
  for (const auto& [resource_id, owner_id] : locks) {
    msg.resource_ids.push_back(resource_id);
    msg.owner_ids.push_back(owner_id);
  }
  std::set<std::string> waiting_resources;
  for (const auto& item : context_.route_wait_queues) {
    waiting_resources.insert(item.first);
  }
  for (const auto& resource_id : waiting_resources) {
    const auto& queue = context_.route_wait_queues.at(resource_id);
    for (std::size_t index = 0; index < queue.size(); ++index) {
      msg.waiting_resource_ids.push_back(resource_id);
      msg.waiting_robot_ids.push_back(queue[index].robot_id);
      msg.waiting_priorities.push_back(queue[index].priority);
      msg.waiting_positions.push_back(static_cast<int32_t>(index));
    }
  }
  msg.grant_count = grant_count_;
  msg.queue_count = queue_count_;
  msg.deadlock_check_count = deadlock_check_count_;
  msg.deadlock_count = deadlock_count_;
  msg.deadlock_robot_ids = deadlock_robot_ids_;
  msg.last_resolution_action = last_resolution_action_;
  msg.last_resolution_robot_id = last_resolution_robot_id_;
  msg.last_resolution_ms = last_resolution_ms_;
  msg.resolved_count = resolved_count_;
  msg.last_detection_us = last_detection_us_;
  msg.max_detection_us = max_detection_us_;
  msg.reroute_count = reroute_count_;
  msg.backoff_count = backoff_count_;
  msg.pause_count = pause_count_;
  traffic_state_pub_->publish(msg);
}

void TrafficService::RequestRouteSegmentService(
    const std::shared_ptr<robot_interfaces_mission::srv::RequestRouteSegment::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::RequestRouteSegment::Response>&
        response) {
  std::vector<std::string> path;
  for (const auto& station : request->station_path) {
    path.push_back(SanitizeId(station));
  }
  const auto decision = RequestRouteSegment(
      SanitizeId(request->robot_id), SanitizeId(request->from_station),
      SanitizeId(request->to_station), request->priority, path,
      SanitizeId(request->goal_station));
  response->success = decision.granted || decision.queued;
  response->granted = decision.granted;
  response->queued = decision.queued;
  response->replan_required = decision.replan_required;
  response->resource_ids = decision.resource_ids;
  response->service_epoch = context_.traffic_service_epoch;
  response->resource_revisions = decision.resource_revisions;
  response->blocking_resource_ids = decision.blocking_resource_ids;
  response->blocking_owner_ids = decision.blocking_owner_ids;
  response->mode = context_.traffic_reservation_mode;
  response->message = decision.message;
}

void TrafficService::ReleaseRouteSegmentService(
    const std::shared_ptr<robot_interfaces_mission::srv::ReleaseRouteSegment::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::ReleaseRouteSegment::Response>&
        response) {
  const auto robot_id = SanitizeId(request->robot_id);
  if (robot_id.empty()) {
    response->success = false;
    response->message = "release route segment requires a robot_id";
    return;
  }
  const auto decision = ReleaseRouteSegment(
      robot_id, request->resource_ids, request->expected_service_epoch,
      request->expected_revisions);
  if (decision.invalid_expected || decision.release_gate_denied) {
    response->success = false;
    response->message = decision.message;
    return;
  }
  response->success = true;
  response->released_resource_ids = decision.released_resource_ids;
  for (const auto& grant : decision.granted) {
    response->granted_robot_ids.push_back(grant.robot_id);
  }
  response->message = decision.message;
}

std::vector<std::string> TrafficService::BuildRouteLockIds(
    const std::vector<std::string>& station_path) const {
  return robot_tasks::BuildRouteLockIds(
      station_path, context_.traffic_intersection_locks_enabled);
}

bool TrafficService::ReserveRouteLocksForMission(
    const std::string& mission_id, const std::string& owner_id,
    const std::vector<std::string>& route_lock_ids, std::string* message) {
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    if (message != nullptr) {
      *message = blocked;
    }
    return false;
  }
  if (TouchesUnreconciled(route_lock_ids)) {
    if (message != nullptr) {
      *message = kUnreconciledBlocked;
    }
    return false;
  }
  auto candidate = MakeCandidate();
  auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
  if (!robot_tasks::ReserveRouteLocksForMission(
          state.route_locks, state.route_locks_by_mission, mission_id, owner_id,
          route_lock_ids, message, &state.route_lock_revisions, &state.next_route_lock_revision)) {
    return false;
  }
  return CommitCandidate(candidate, /*granting=*/true, message);
}

bool TrafficService::RollbackMissionRouteReservation(
    TrafficLockState previous, std::string* message) {
  if (!PersistenceEnabled()) {
    context_.route_locks = std::move(previous.route_locks);
    context_.route_lock_revisions = std::move(previous.route_lock_revisions);
    context_.route_locks_by_mission = std::move(previous.route_locks_by_mission);
    context_.next_route_lock_revision = previous.next_route_lock_revision;
    return true;
  }
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    if (message != nullptr) {
      *message = blocked;
    }
    return false;
  }
  auto candidate = MakeCandidate();
  candidate->route_locks = std::move(previous.route_locks);
  candidate->route_lock_revisions = std::move(previous.route_lock_revisions);
  candidate->route_locks_by_mission = std::move(previous.route_locks_by_mission);
  candidate->next_route_lock_revision =
      std::max(context_.next_route_lock_revision, previous.next_route_lock_revision);
  return CommitCandidate(candidate, /*granting=*/false, message);
}

void TrafficService::ReleaseRouteLocksForMission(const std::string& mission_id) {
  if (!GrantBlockReason().empty()) {
    return;
  }
  if (!PersistenceEnabled()) {
    robot_tasks::ReleaseRouteLocksForMission(
        context_.route_locks, context_.route_locks_by_mission, mission_id,
        &context_.route_lock_revisions);
    PruneActiveBackoffReservations(context_);
    return;
  }
  auto candidate = MakeCandidate();
  robot_tasks::ReleaseRouteLocksForMission(
      candidate->route_locks, candidate->route_locks_by_mission, mission_id,
      &candidate->route_lock_revisions);
  PruneActiveBackoffReservations(*candidate);
  for (const auto& resource_id : unreconciled_resource_ids_) {
    const auto orig_it = context_.route_locks.find(resource_id);
    if (orig_it == context_.route_locks.end()) {
      continue;
    }
    const auto cand_it = candidate->route_locks.find(resource_id);
    if (cand_it == candidate->route_locks.end() || cand_it->second != orig_it->second) {
      return;
    }
  }
  (void)CommitCandidate(candidate, /*granting=*/false);
}

void TrafficService::BlockStationRoute(
    const std::shared_ptr<robot_interfaces_mission::srv::BlockStationRoute::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::BlockStationRoute::Response>& response) {
  const auto from = SanitizeId(request->from_station);
  const auto to = SanitizeId(request->to_station);
  const auto lock_id = RouteLockId(from, to);
  const auto catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  if (!catalog.has_value()) {
    response->success = false;
    response->message = "failed to load station catalog: " + context_.station_file;
    response->resource_id = lock_id;
    return;
  }
  const auto reason = SanitizeId(request->reason.empty() ? "manual" : request->reason);
  const auto decision = robot_tasks::PlanTrafficBlock(
      robot_tasks::TrafficBlockRequest{
          from, to, reason,
          robot_tasks::FindStation(*catalog, from) != nullptr &&
              robot_tasks::FindStation(*catalog, to) != nullptr,
          robot_tasks::FindRoutePath(*catalog, from, to).has_value()},
      context_.route_locks);
  if (decision.mutate_state) {
    context_.route_locks[decision.resource_id] = decision.owner_id;
    context_.manual_route_blocks.insert(decision.resource_id);
    // 等在被封路段上的车移出队列，通知它们重新规划。
    for (const auto& waiter :
         robot_tasks::PlanRouteBlockWaiterReplan(decision.resource_id, context_.route_wait_queues)) {
      NotifyGrant(
          "replan",
          RouteGrant{waiter.robot_id, waiter.from_station, waiter.to_station, waiter.resource_ids});
    }
  }
  response->success = decision.success;
  response->message = decision.message;
  response->resource_id = decision.resource_id;
}

void TrafficService::UnblockStationRoute(
    const std::shared_ptr<robot_interfaces_mission::srv::UnblockStationRoute::Request>& request,
    const std::shared_ptr<robot_interfaces_mission::srv::UnblockStationRoute::Response>&
        response) {
  const auto from = SanitizeId(request->from_station);
  const auto to = SanitizeId(request->to_station);
  const auto decision = robot_tasks::PlanTrafficUnblock(from, to, context_.route_locks);
  if (decision.mutate_state) {
    auto candidate = MakeCandidate();
    auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
    state.route_locks.erase(decision.resource_id);
    state.route_lock_revisions.erase(decision.resource_id);
    state.manual_route_blocks.erase(decision.resource_id);
    std::vector<RouteGrant> granted;
    if (GrantBlockReason().empty()) {
      granted = PlanWaitGrants(state, {decision.resource_id});
    }
    std::string commit_error;
    if (PersistenceEnabled()) {
      if (!granted.empty()) {
        if (!CommitCandidate(candidate, /*granting=*/true, &commit_error)) {
          response->success = false;
          response->message = commit_error;
          response->resource_id = decision.resource_id;
          return;
        }
      } else {
        static_cast<TrafficRouteState&>(context_) = std::move(*candidate);
      }
    }
    for (const auto& grant : granted) {
      NotifyGrant("granted", grant);
    }
  }
  response->success = decision.success;
  response->message = decision.message;
  response->resource_id = decision.resource_id;
}

void TrafficService::ListTrafficReservations(
    const std::shared_ptr<robot_interfaces_mission::srv::ListTrafficReservations::Response>&
        response) const {
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    response->success = false;
    response->message = blocked;
    return;
  }
  response->success = true;
  response->message =
      "loaded " + std::to_string(context_.route_locks.size()) + " traffic reservation(s)";
  for (const auto& [resource_id, owner_id] : context_.route_locks) {
    response->resource_ids.push_back(resource_id);
    response->owner_ids.push_back(owner_id);
    response->reservation_types.push_back(
        robot_tasks::IsTrafficBlockOwner(owner_id) ? "blocked" : "mission");
  }
}

void TrafficService::ClearTrafficReservation(
    const std::shared_ptr<robot_interfaces_mission::srv::ClearTrafficReservation::Request>&
        request,
    const std::shared_ptr<robot_interfaces_mission::srv::ClearTrafficReservation::Response>&
        response) {
  if (const auto blocked = GrantBlockReason(); !blocked.empty()) {
    response->success = false;
    response->message = blocked;
    return;
  }
  const auto decision =
      robot_tasks::PlanTrafficReservationClear(request->resource_id, context_.route_locks);
  if (!decision.success) {
    response->success = false;
    response->message = decision.message;
    response->owner_id = decision.owner_id;
    return;
  }
  if (PersistenceEnabled()) {
    const auto impact = PlanTrafficClearImpact(
        request->resource_id, context_.route_locks, paused_group_of_);
    if (ClearTouchesUnreconciled(impact)) {
      response->success = false;
      response->owner_id = decision.owner_id;
      response->message = kUnreconciledBlocked;
      return;
    }
  }
  auto candidate = MakeCandidate();
  auto& state = candidate ? *candidate : static_cast<TrafficRouteState&>(context_);
  if (decision.erase_resource) {
    state.route_locks.erase(decision.resource_id);
    state.route_lock_revisions.erase(decision.resource_id);
    state.manual_route_blocks.erase(decision.resource_id);
  }
  std::vector<std::string> resume_robots;
  if (!decision.release_mission_id.empty()) {
    // 保留普通清场按任务释放语义（旧数据可能残留任务号）。
    robot_tasks::ReleaseRouteLocksForMission(
        state.route_locks, state.route_locks_by_mission, decision.release_mission_id,
        &state.route_lock_revisions);
    // 兜底暂停的车：运维清除其中任一辆车的占用即恢复整组。
    resume_robots = PausedGroupMembers(paused_group_of_, decision.release_mission_id);
  }
  if (PersistenceEnabled()) {
    for (const auto& resource_id : unreconciled_resource_ids_) {
      const auto orig_it = context_.route_locks.find(resource_id);
      if (orig_it == context_.route_locks.end()) {
        continue;
      }
      const auto cand_it = state.route_locks.find(resource_id);
      if (cand_it == state.route_locks.end() || cand_it->second != orig_it->second) {
        response->success = false;
        response->owner_id = decision.owner_id;
        response->message = kUnreconciledBlocked;
        return;
      }
    }
  }
  PruneActiveBackoffReservations(state);
  const auto granted = PlanWaitGrants(state, {}, resume_robots);
  std::string commit_error;
  if (!CommitCandidate(candidate, !granted.empty(), &commit_error)) {
    response->success = false;
    response->owner_id = decision.owner_id;
    response->message = commit_error;
    return;
  }
  UnfreezePausedRobots(resume_robots);
  for (const auto& grant : granted) {
    NotifyGrant("granted", grant);
  }
  response->success = decision.success;
  response->message = decision.message;
  response->owner_id = decision.owner_id;
}

void TrafficService::DetectTrafficDeadlock(
    const std::shared_ptr<robot_interfaces_mission::srv::DetectTrafficDeadlock::Response>&
        response) const {
  response->success = true;
  const auto decision = robot_tasks::PlanTrafficDeadlockDetection(
      context_.route_locks, context_.route_wait_queues, context_.whole_route_retry_waits,
      context_.route_holds, NowSeconds());
  response->deadlocked = decision.deadlocked;
  response->mission_ids = decision.mission_ids;
  response->conflict_resource_ids = decision.conflict_resource_ids;
  response->conflict_station_ids = decision.conflict_station_ids;
  response->descriptions = decision.descriptions;
  response->message = decision.message;
}

// ---------------------------------------------------------------------------
// M3 等待图死锁检测与解除
// ---------------------------------------------------------------------------

void TrafficService::HandlePeelingRelease(
    const std::string& robot_id, const std::vector<std::string>& released_resource_ids) {
  if (std::none_of(released_resource_ids.begin(), released_resource_ids.end(),
                   [](const auto& id) { return id.rfind("route_node:", 0) == 0; })) {
    return;
  }
  bool recheck = false;
  for (auto it = active_deadlocks_.begin(); it != active_deadlocks_.end();) {
    if (it->second.peeling_robot_id == robot_id) {
      peeling_recheck_keys_.insert(it->first);
      it = active_deadlocks_.erase(it);
      recheck = true;
    } else {
      ++it;
    }
  }
  if (recheck) {
    RunDeadlockCheck();
  }
}

void TrafficService::RunDeadlockCheck() {
  const double now = NowSeconds();
  robot_tasks::PruneWholeRouteRetryWaits(context_.whole_route_retry_waits, now);

  const auto started = std::chrono::steady_clock::now();
  const auto edges = robot_tasks::BuildWaitGraph(
      context_.route_locks, context_.route_wait_queues, context_.whole_route_retry_waits,
      context_.route_holds, now);
  const auto cycles = robot_tasks::FindWaitCycles(edges);
  last_detection_us_ =
      std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - started)
          .count();
  max_detection_us_ = std::max(max_detection_us_, last_detection_us_);
  ++deadlock_check_count_;

  deadlock_robot_ids_.clear();
  std::unordered_set<std::string> current_cycle_keys;
  for (const auto& cycle : cycles) {
    current_cycle_keys.insert(robot_tasks::WaitCycleKey(cycle));
    deadlock_robot_ids_.insert(
        deadlock_robot_ids_.end(), cycle.robot_ids.begin(), cycle.robot_ids.end());
  }
  for (auto it = deferred_backoff_since_s_.begin(); it != deferred_backoff_since_s_.end();) {
    if (current_cycle_keys.count(it->first) == 0U) {
      it = deferred_backoff_since_s_.erase(it);
    } else {
      ++it;
    }
  }
  std::sort(deadlock_robot_ids_.begin(), deadlock_robot_ids_.end());

  const auto update =
      robot_tasks::TrackDeadlocks(active_deadlocks_, cycles, now, yield_timeout_s_);
  for (const auto& resolved : update.resolved) {
    ++resolved_count_;
    last_resolution_action_ = resolved.deadlock.action;
    last_resolution_robot_id_ = resolved.deadlock.yield_robot_id;
    last_resolution_ms_ = resolved.resolution_ms;
    RCLCPP_INFO(
        node_->get_logger(), "traffic deadlock resolved after %.0f ms (%s by %s): %s",
        resolved.resolution_ms,
        resolved.deadlock.action.empty() ? "no action" : resolved.deadlock.action.c_str(),
        resolved.deadlock.yield_robot_id.empty() ? "-" : resolved.deadlock.yield_robot_id.c_str(),
        robot_tasks::DescribeWaitCycle(resolved.deadlock.cycle).c_str());
  }
  std::optional<StationCatalog> catalog;
  if (!update.new_cycles.empty() && deadlock_resolution_enabled_) {
    catalog = robot_tasks::LoadStationCatalog(context_.station_file);
  }
  for (const auto& cycle : update.new_cycles) {
    const auto key = robot_tasks::WaitCycleKey(cycle);
    const bool from_peeling_release = peeling_recheck_keys_.erase(key) > 0U;
    bool from_deferred_backoff = false;
    if (const auto def_it = deferred_backoff_since_s_.find(key);
        def_it != deferred_backoff_since_s_.end()) {
      if (yield_timeout_s_ > 0.0 && (now - def_it->second) < yield_timeout_s_) {
        from_deferred_backoff = true;
      } else {
        deferred_backoff_since_s_.erase(def_it);
      }
    }
    int occurrences = 0;
    if (!from_peeling_release && !from_deferred_backoff) {
      ++deadlock_count_;
      occurrences = robot_tasks::RecordDeadlockOccurrence(deadlock_history_, key, now);
      RCLCPP_WARN(
          node_->get_logger(), "traffic deadlock detected (#%d in 30s, check %.1f us): %s",
          occurrences, last_detection_us_, robot_tasks::DescribeWaitCycle(cycle).c_str());
    }
    ActiveDeadlock entry{cycle, now, "", ""};
    bool record_active = true;

    if (deadlock_resolution_enabled_) {
      if (occurrences >= 3) {
        deferred_backoff_since_s_.erase(key);
        PauseDeadlockedRobots(cycle, "3rd wait cycle within 30 s");
        entry.action = "pause";
      } else if (!catalog.has_value()) {
        RCLCPP_ERROR(
            node_->get_logger(), "traffic deadlock: failed to load station catalog %s",
            context_.station_file.c_str());
      } else {
        std::unordered_map<std::string, TrafficWaitInfo> info;
        const auto add_wait_info = [&](const std::string& robot_id) {
          if (const auto wait = robot_tasks::FindTrafficWaitInfo(
                  robot_id, context_.route_wait_queues, context_.whole_route_retry_waits, now)) {
            info.emplace(robot_id, *wait);
          }
        };
        for (const auto& robot_id : cycle.robot_ids) {
          add_wait_info(robot_id);
        }
        for (const auto& edge : edges) {
          if (info.count(edge.from_robot_id) == 0U) {
            add_wait_info(edge.from_robot_id);
          }
        }
        const BackoffReservationSnapshot planning_snapshot{
            context_.route_locks, context_.route_lock_revisions, context_.manual_route_blocks,
            context_.route_holds, context_.route_wait_queues};
        const auto plan = robot_tasks::PlanDeadlockResolution(
            cycle, info, *catalog, context_.route_locks, context_.route_holds, edges,
            yield_hold_s_, Rolling(), yield_home_owners_);
        const auto& yielder = plan.robot_id;
        if (plan.action == "pause") {
          deferred_backoff_since_s_.erase(key);
          PauseDeadlockedRobots(cycle, plan.message);
          entry.action = "pause";
        } else if (Rolling() && plan.action == "backoff") {
          // 3.4：rolling 退避发布前复核全量状态并原子预占全退路（含冲突边、站点与避让终点）。
          if (!GrantBlockReason().empty()) {
            record_active = false;
            deferred_backoff_since_s_.emplace(key, now);
            RCLCPP_WARN(
                node_->get_logger(),
                "traffic deadlock rolling backoff blocked: %s", GrantBlockReason().c_str());
          } else {
            TrafficRouteState candidate_state = static_cast<const TrafficRouteState&>(context_);
            const auto prealloc = robot_tasks::PrepareRollingBackoffReservation(
                plan, planning_snapshot, context_.traffic_intersection_locks_enabled,
                candidate_state.route_locks, candidate_state.route_lock_revisions,
                candidate_state.next_route_lock_revision, candidate_state.manual_route_blocks,
                candidate_state.route_holds, candidate_state.route_wait_queues);
            if (!prealloc.reserved) {
              record_active = false;
              deferred_backoff_since_s_.emplace(key, now);
              RCLCPP_WARN(
                  node_->get_logger(),
                  "traffic deadlock rolling backoff preallocation aborted without partial commit: %s",
                  prealloc.message.c_str());
            } else {
              candidate_state.active_backoff_reservations[yielder] = prealloc.resource_ids;
              robot_tasks::WithdrawRouteWaits(yielder, candidate_state.route_wait_queues);
              bool committed = true;
              if (PersistenceEnabled()) {
                std::optional<TrafficRouteState> candidate_opt(std::move(candidate_state));
                std::string commit_error;
                committed = CommitCandidate(candidate_opt, /*granting=*/true, &commit_error);
                if (!committed) {
                  record_active = false;
                  deferred_backoff_since_s_.emplace(key, now);
                  RCLCPP_ERROR(
                      node_->get_logger(),
                      "traffic deadlock rolling backoff persistence failed: %s",
                      commit_error.c_str());
                }
              } else {
                static_cast<TrafficRouteState&>(context_) = std::move(candidate_state);
              }
              if (committed) {
                deferred_backoff_since_s_.erase(key);
                context_.whole_route_retry_waits.erase(yielder);
                PublishYield(plan);
                ++backoff_count_;
                last_resolution_action_ = plan.action;
                last_resolution_robot_id_ = yielder;
                last_resolution_ms_ = -1.0;
                entry.action = plan.action;
                entry.yield_robot_id = yielder;
                if (plan.peeling) {
                  entry.peeling_robot_id = yielder;
                  entry.peeling_started_s = now;
                }
                RCLCPP_WARN(
                    node_->get_logger(),
                    "traffic deadlock resolution (preallocated %zu backoff resources): %s",
                    prealloc.resource_ids.size(), plan.message.c_str());
              }
            }
          }
        } else {
          deferred_backoff_since_s_.erase(key);
          // 撤掉让路车的等待，断开它在等待图上的出边。
          robot_tasks::WithdrawRouteWaits(yielder, context_.route_wait_queues);
          context_.whole_route_retry_waits.erase(yielder);
          PublishYield(plan);
          (plan.action == "reroute" ? reroute_count_ : backoff_count_)++;
          last_resolution_action_ = plan.action;
          last_resolution_robot_id_ = yielder;
          last_resolution_ms_ = -1.0;
          entry.action = plan.action;
          entry.yield_robot_id = yielder;
          if (plan.peeling) {
            entry.peeling_robot_id = yielder;
            entry.peeling_started_s = now;
          }
          RCLCPP_WARN(node_->get_logger(), "traffic deadlock resolution: %s", plan.message.c_str());
        }
      }
    }
    if (record_active) {
      active_deadlocks_[key] = entry;
    }
  }
  peeling_recheck_keys_.clear();
  // 这里不立即补授予：本函数可能在任务中枢自己的申请调用里被触发，立即授予会重入
  // 授予回调。暂扣表由 1 Hz 定时器里的补授予重算。
}

void TrafficService::PauseDeadlockedRobots(const WaitCycle& cycle, const std::string& reason) {
  const auto key = robot_tasks::WaitCycleKey(cycle);
  for (const auto& robot_id : cycle.robot_ids) {
    frozen_robot_ids_.insert(robot_id);
    paused_group_of_[robot_id] = key;
    DeadlockYieldPlan plan;
    plan.robot_id = robot_id;
    plan.action = "pause";
    plan.cycle_robot_ids = cycle.robot_ids;
    PublishYield(plan);
  }
  ++pause_count_;
  last_resolution_action_ = "pause";
  last_resolution_robot_id_ = key;
  last_resolution_ms_ = -1.0;
  RCLCPP_ERROR(
      node_->get_logger(),
      "traffic deadlock fallback: pausing %s (%s); clear one of their reservations via "
      "/v2/clear_traffic_reservation to resume",
      key.c_str(), reason.c_str());
}

void TrafficService::UnfreezePausedRobots(const std::vector<std::string>& robot_ids) {
  if (robot_ids.empty()) {
    return;
  }
  const auto key = paused_group_of_.at(robot_ids.front());
  for (const auto& robot_id : robot_ids) {
    frozen_robot_ids_.erase(robot_id);
    paused_group_of_.erase(robot_id);
  }
  RCLCPP_INFO(node_->get_logger(), "traffic deadlock fallback: resumed %s", key.c_str());
}

void TrafficService::PublishYield(const DeadlockYieldPlan& plan) {
  robot_interfaces_mission::msg::TrafficYield msg;
  msg.stamp = node_->now();
  msg.robot_id = plan.robot_id;
  msg.action = plan.action;
  msg.cycle_robot_ids = plan.cycle_robot_ids;
  msg.avoid_resource_ids = plan.avoid_resource_ids;
  msg.station_path = plan.station_path;
  msg.hold_s = plan.hold_s;
  traffic_yield_pub_->publish(msg);
}

}  // namespace robot_tasks
