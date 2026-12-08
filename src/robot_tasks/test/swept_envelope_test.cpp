#include "robot_tasks/swept_envelope.hpp"
#include "robot_tasks/traffic_reservation.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace {

using namespace robot_tasks;

const ConflictPolygon kBend{{0.0, 0.0}, {2.0, 0.0}, {2.0, 1.2}, {0.0, 1.2}};
constexpr InflatedFootprint kTailInBend{{{1.5, 0.0}, {4.5, 1.5}, {4.0, 2.5}, {1.0, 1.0}}};
constexpr InflatedFootprint kBeyondBend{{{4.5, 0.0}, {7.5, 1.5}, {7.0, 2.5}, {4.0, 1.0}}};

void Require(bool condition, const char* message) {
  if (!condition) {
    throw std::runtime_error(message);
  }
}

void TestFootprintSeparation() {
  const InflatedFootprint square{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
  const ConflictPolygon diagonal{{0.75, 1.75}, {1.75, 0.75}, {1.75, 1.75}};
  Require(IsFootprintClearedFromConflictZone(square, diagonal),
          "strict separation must also use the conflict zone's diagonal normal");
  Require(!IsFootprintClearedFromConflictZone(square, {{0.5, 1.5}, {1.5, 0.5}, {1.5, 1.5}}),
          "contact on a diagonal axis must block release");
  Require(!IsFootprintClearedFromConflictZone(square, {{1, 0}, {2, 0}, {2, 1}, {1, 1}}),
          "edge contact must block release");
  Require(!IsFootprintClearedFromConflictZone(square, {{1, 1}, {2, 1}, {2, 2}, {1, 2}}),
          "point contact must block release");
  Require(!IsFootprintClearedFromConflictZone(square, {{1, 0}, {2, -1}, {2, 1}}),
          "point-to-edge contact must block release");
  Require(!IsFootprintClearedFromConflictZone(square, {{-1, -1}, {2, -1}, {2, 2}, {-1, 2}}),
          "the conflict zone containing the footprint must block release");
  Require(!IsFootprintClearedFromConflictZone(square, {{0.2, 0.2}, {0.8, 0.2}, {0.2, 0.8}}),
          "the footprint containing the conflict zone must block release");

  auto forward = kBeyondBend;
  auto overlapping = kTailInBend;
  for (int footprint_order = 0; footprint_order < 2; ++footprint_order) {
    auto bend = kBend;
    for (int zone_order = 0; zone_order < 2; ++zone_order) {
      Require(IsFootprintClearedFromConflictZone(forward, bend), "clear rotated footprint");
      Require(!IsFootprintClearedFromConflictZone(overlapping, bend), "rotated tail still overlaps");
      std::reverse(bend.begin(), bend.end());
    }
    std::reverse(forward.begin(), forward.end());
    std::reverse(overlapping.begin(), overlapping.end());
  }
}

void TestInvalidGeometry() {
  const auto nan = std::numeric_limits<double>::quiet_NaN();
  const auto infinity = std::numeric_limits<double>::infinity();
  const InflatedFootprint square{{{0, 0}, {1, 0}, {1, 1}, {0, 1}}};
  const ConflictPolygon disjoint{{3, 0}, {4, 0}, {4, 1}, {3, 1}};
  const std::vector<std::pair<const char*, ConflictPolygon>> invalid_zones{
      {"empty zone", {}},
      {"too few vertices", {{3, 0}, {4, 1}}},
      {"concave zone", {{3, 0}, {5, 0}, {4, 0.5}, {5, 1}, {3, 1}}},
      {"self-intersecting zone", {{3, 0}, {4, 1}, {4, 0}, {3, 1}}},
      {"zero area zone", {{3, 0}, {4, 0}, {5, 0}}},
      {"repeated vertex", {{3, 0}, {4, 0}, {4, 1}, {3, 1}, {4, 0}}},
      {"backtracking edge", {{3, 0}, {4, 0}, {3.5, 0}, {5, 0}, {5, 1}, {3, 1}}},
      {"infinite zone coordinate", {{3, 0}, {infinity, 1}, {3, 1}}},
      {"NaN zone coordinate", {{3, 0}, {4, nan}, {3, 1}}},
  };
  for (const auto& [reason, zone] : invalid_zones) {
    Require(!IsFootprintClearedFromConflictZone(square, zone), reason);
  }
  Require(IsFootprintClearedFromConflictZone(square, {{3, 0}, {3.5, 0}, {4, 0}, {4, 1}, {3, 1}}),
          "a redundant vertex along a straight edge can preserve convexity");

  const std::vector<InflatedFootprint> invalid_footprints{
      {{{0, 0}, {1, 1}, {1, 0}, {0, 1}}},
      {{{0, 0}, {1, 0}, {0.4, 0.4}, {0, 1}}},
      {{{0, 0}, {1, 0}, {1, 0}, {0, 1}}},
      {{{0, 0}, {0.5, 0}, {1, 0}, {0, 1}}},
      {{{0, 0}, {0.25, 0}, {0.5, 0}, {1, 0}}},
      {{{0, 0}, {1, 0}, {1, 1}, {nan, 1}}},
      {{{0, 0}, {1, 0}, {1, 1}, {0, infinity}}},
  };
  for (const auto& footprint : invalid_footprints) {
    Require(!IsFootprintClearedFromConflictZone(footprint, disjoint), "invalid footprint");
  }
}

void TestArithmeticDomainBoundary() {
  constexpr double limit = 0x1p492;
  const double outside = std::nextafter(limit, std::numeric_limits<double>::infinity());
  InflatedFootprint footprint{{{-limit, -limit}, {0, -limit}, {0, 0}, {-limit, 0}}};
  ConflictPolygon zone{{limit / 2, 0}, {limit, 0}, {limit, limit / 2}, {limit / 2, limit / 2}};
  Require(IsFootprintClearedFromConflictZone(footprint, zone),
          "both signs of the arithmetic limit must allow provable separation");
  zone[1].x = outside;
  Require(!IsFootprintClearedFromConflictZone(footprint, zone),
          "one conflict vertex just above the limit must block release");
  zone[1].x = limit;
  footprint[0].y = -outside;
  Require(!IsFootprintClearedFromConflictZone(footprint, zone),
          "one footprint vertex just below the negative limit must block release");
}

auto WaiterFields(const RouteWaiter& waiter) {
  return std::tie(waiter.robot_id, waiter.from_station, waiter.to_station, waiter.priority,
                  waiter.sequence, waiter.resource_ids, waiter.goal_station, waiter.since_s);
}

void TestBendReleaseGate() {
  enum class Freshness { kConfirmedFresh, kExpired, kUnknownClock, kMissing };
  constexpr std::uint64_t epoch = 101;
  const std::string resource = "route_edge:bend__exit";
  const std::string destination = "route_node:exit";
  const std::vector<std::string> resources{resource};
  RouteLockMap locks;
  RouteLockRevisionMap revisions;
  RouteWaitQueueMap queues;
  RouteHoldMap holds{{"route_edge:other", {"C", 9}}};
  const RouteWaitGrantOptions options{41.0, 20.0, nullptr};
  std::uint64_t next_revision = 0;
  std::uint64_t sequence = 1;
  const auto first = PlanRouteSegmentRequest(
      {"A", "bend", "exit", resources, 0, true, "exit", 1.0}, locks, queues, &sequence,
      &holds, &revisions, &next_revision);
  Require(first.granted && first.resource_revisions == std::vector<std::uint64_t>{1},
          "A must hold the matching lease");
  Require(PlanRouteSegmentRequest(
              {"B", "exit", "bend", {resource, destination}, 7, true, "bend", 2.0}, locks,
              queues, &sequence, &holds, &revisions, &next_revision).queued,
          "B must queue on A's bend resource");
  const auto original_locks = locks;
  const auto original_revisions = revisions;
  const auto original_queues = queues;
  const auto original_holds = holds;
  const auto original_counter = next_revision;
  const auto original_sequence = sequence;

  Freshness freshness = Freshness::kConfirmedFresh;
  const InflatedFootprint* footprint = &kTailInBend;
  const ConflictPolygon* conflict_zone = &kBend;
  int gate_calls = 0;
  const RouteReleaseGate gate = [&](const auto& robot, const auto& candidates) {
    ++gate_calls;
    Require(robot == "A" && candidates == resources, "gate must see the releasable resource");
    return freshness == Freshness::kConfirmedFresh && footprint != nullptr &&
                   IsFootprintClearedFromConflictZone(*footprint, *conflict_zone)
               ? RouteReleaseGateResult::kAllow
               : RouteReleaseGateResult::kDeny;
  };
  const auto release = [&](std::uint64_t expected_epoch, const auto& expected_revisions) {
    return PlanRouteSegmentRelease("A", resources, expected_epoch, expected_revisions, epoch,
                                   locks, queues, &revisions, &next_revision, options, &holds, gate);
  };
  const auto require_unchanged = [&](const RouteSegmentReleaseDecision& result) {
    Require(result.released_resource_ids.empty() && result.granted.empty(), "no release or grant");
    Require(locks == original_locks && revisions == original_revisions, "locks and revisions unchanged");
    Require(next_revision == original_counter && sequence == original_sequence, "counters unchanged");
    Require(queues.size() == original_queues.size(), "wait queue keys unchanged");
    for (const auto& [id, expected] : original_queues) {
      const auto& actual = queues.at(id);
      Require(actual.size() == expected.size(), "same number of waiters");
      Require(std::equal(actual.begin(), actual.end(), expected.begin(), [](const auto& a, const auto& b) {
                return WaiterFields(a) == WaiterFields(b);
              }), "waiter data and queue order unchanged");
    }
    Require(holds.size() == original_holds.size(), "hold keys unchanged");
    for (const auto& [id, expected] : original_holds) {
      const auto& actual = holds.at(id);
      Require(actual.robot_id == expected.robot_id && actual.priority == expected.priority,
              "hold owners and priorities unchanged");
    }
  };

  Require((kTailInBend[0].x + kTailInBend[2].x) / 2.0 > 2.0,
          "A's center is beyond the end of the bend");
  const auto blocked_by_tail = release(epoch, first.resource_revisions);
  Require(blocked_by_tail.release_gate_denied && !blocked_by_tail.invalid_expected,
          "fresh pose with tail still in the bend must be denied by the gate");
  require_unchanged(blocked_by_tail);

  const auto require_geometry_denied = [&](const InflatedFootprint& tested_footprint,
                                            const ConflictPolygon& tested_zone, const char* reason) {
    Require(!IsFootprintClearedFromConflictZone(tested_footprint, tested_zone), reason);
    footprint = &tested_footprint;
    conflict_zone = &tested_zone;
    const auto denied = release(epoch, first.resource_revisions);
    footprint = &kTailInBend;
    conflict_zone = &kBend;
    Require(denied.release_gate_denied && !denied.invalid_expected, reason);
    require_unchanged(denied);
  };

  for (const auto& [side, reason] : {
           std::pair{0x1p500, "audit case: separated 2^500 rectangles are outside the arithmetic domain"},
           std::pair{0x1p512, "finite coordinates whose raw side product can overflow binary64"}}) {
    const InflatedFootprint square{{{0, 0}, {side, 0}, {side, side}, {0, side}}};
    const ConflictPolygon zone{{2 * side, 0}, {3 * side, 0}, {3 * side, side}, {2 * side, side}};
    require_geometry_denied(square, zone, reason);
  }

  // 足迹在 x+y<=0 内。冲突区尖端刚越过 x+y=0，但边法线投影的向外区间仍重叠。
  const InflatedFootprint diagonal{{{1, -1}, {-1, 1}, {-3, -1}, {-1, -3}}};
  ConflictPolygon narrow_gap{{0x1p-200, 0}, {2, 1}, {1, 2}};
  require_geometry_denied(diagonal, narrow_gap, "diagonal projection intervals overlap");
  narrow_gap.front().x = 0.125;
  Require(IsFootprintClearedFromConflictZone(diagonal, narrow_gap),
          "rotated footprint must clear when the diagonal gap is provable");

  for (const auto state : {Freshness::kExpired, Freshness::kUnknownClock, Freshness::kMissing}) {
    freshness = state;
    footprint = state == Freshness::kMissing ? nullptr : &kBeyondBend;
    const auto denied = release(epoch, first.resource_revisions);
    Require(denied.release_gate_denied && !denied.invalid_expected, "unconfirmed pose must be denied");
    require_unchanged(denied);
  }

  const std::vector<std::uint64_t> stale_revision{2U};
  const auto stale_epoch = release(epoch - 1, first.resource_revisions);
  const auto stale_lease = release(epoch, stale_revision);
  const auto malformed = release(epoch, std::vector<std::uint64_t>{0U});
  for (const auto* ignored : {&stale_epoch, &stale_lease}) {
    Require(!ignored->invalid_expected && !ignored->release_gate_denied, "ignore stale leases");
    require_unchanged(*ignored);
  }
  Require(malformed.invalid_expected && !malformed.release_gate_denied, "token format is checked first");
  require_unchanged(malformed);
  Require(gate_calls == 7, "only matching leases reach the gate");

  freshness = Freshness::kConfirmedFresh;
  footprint = &kBeyondBend;
  const auto allowed = release(epoch, first.resource_revisions);
  Require(!allowed.release_gate_denied && !allowed.invalid_expected && gate_calls == 8,
          "fresh and strictly separated footprint must allow retry");
  Require(allowed.released_resource_ids == resources && allowed.granted.size() == 1,
          "A releases and the waiting vehicle is granted its full segment");
  const auto& grant = allowed.granted.front();
  Require(grant.robot_id == "B" && grant.service_epoch == epoch &&
              grant.resource_ids == std::vector<std::string>{resource, destination} &&
              grant.resource_revisions == std::vector<std::uint64_t>{2, 3},
          "B must receive new lease tokens");
  Require(locks == RouteLockMap{{resource, "B"}, {destination, "B"}} &&
              revisions == RouteLockRevisionMap{{resource, 2}, {destination, 3}} &&
              next_revision == 3 && queues.empty() && holds.empty(),
          "existing grant logic commits locks, revisions, and waiter and hold updates");
}

void TestReleaseCandidateFilteringAndCompatibility() {
  RouteLockMap locks{{"edge", "A"}, {"node", "A"}, {"foreign", "B"}, {"other", "A"}};
  RouteLockRevisionMap revisions{{"edge", 2}, {"node", 3}, {"foreign", 4}, {"other", 5}};
  RouteWaitQueueMap queues;
  std::uint64_t next_revision = 5;
  const RouteReleaseGate deny = [](const auto& robot, const auto& candidates) {
    Require(robot == "A" && candidates == std::vector<std::string>{"edge", "other"},
            "candidate list must filter stale and foreign locks and deduplicate matching entries");
    return RouteReleaseGateResult::kDeny;
  };
  const auto denied = PlanRouteSegmentRelease(
      "A", {"edge", "node", "foreign", "missing", "edge", "edge", "other"},
      17, {1, 2, 4, 1, 2, 2, 5}, 17, locks, queues, &revisions, &next_revision, {}, nullptr, deny);
  Require(denied.release_gate_denied && denied.released_resource_ids.empty() && locks.size() == 4,
          "gate denial keeps the entire matching candidate set");

  const auto cli = PlanRouteSegmentRelease("A", {"edge", "edge"}, 0, {}, 17, locks, queues,
                                           &revisions, &next_revision);
  Require(!cli.invalid_expected && !cli.release_gate_denied &&
              cli.released_resource_ids == std::vector<std::string>{"edge"} &&
              revisions.count("edge") == 0,
          "zero epoch and empty revisions keep CLI behavior without a gate");
  const auto all = PlanRouteSegmentRelease("A", {}, 0, {}, 17, locks, queues,
                                          &revisions, &next_revision);
  Require(all.released_resource_ids == std::vector<std::string>{"node", "other"} &&
              locks == RouteLockMap{{"foreign", "B"}} && revisions == RouteLockRevisionMap{{"foreign", 4}},
          "empty resource list still releases all and only A's locks");

  const RouteReleaseGate deny_legacy = [](const auto& robot, const auto& candidates) {
    Require(robot == "B" && candidates == std::vector<std::string>{"foreign"},
            "legacy overload must forward its actual candidates");
    return RouteReleaseGateResult::kDeny;
  };
  const auto legacy = PlanRouteSegmentRelease("B", {}, locks, queues, {}, nullptr, deny_legacy);
  Require(legacy.release_gate_denied && locks.at("foreign") == "B", "legacy overload forwards gate");
}

}  // namespace

int main() {
  try {
    TestFootprintSeparation();
    std::cout << "PASS SAT separation, contact, containment and winding\n";
    TestInvalidGeometry();
    std::cout << "PASS malformed geometry rejection\n";
    TestArithmeticDomainBoundary();
    std::cout << "PASS binary64 arithmetic domain on both signs and both polygons\n";
    TestBendReleaseGate();
    std::cout << "PASS bend-tail and freshness gate, unchanged state and new lease on retry\n";
    std::cout << "PASS 2^500 audit case, finite overflow risk and uncertain projections keep all state\n";
    TestReleaseCandidateFilteringAndCompatibility();
    std::cout << "PASS lease candidate filtering, atomic denial and legacy compatibility\n";
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
  }
  return EXIT_SUCCESS;
}
