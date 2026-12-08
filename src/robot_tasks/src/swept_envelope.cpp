#include "robot_tasks/swept_envelope.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace robot_tasks {
namespace {

using DoubleLimits = std::numeric_limits<double>;
static_assert(DoubleLimits::is_iec559 && DoubleLimits::radix == 2 &&
              DoubleLimits::digits == 53 && DoubleLimits::max_exponent == 1024,
              "SAT coordinate limits require IEEE binary64 input");

// 坐标绝对值上限为 2^e。两坐标相减并向外扩张后至多为 2^(e+2)，
// 两个差值相乘并向外扩张后至多为 2^(2e+5)，两乘积之差至多为 2^(2e+6)。
// 相对 binary64 的最高有限二进制幂 2^1023 留出 32 位指数余量，得 e = 492。
constexpr int kProjectionExponentGrowth = 6;
constexpr int kExponentHeadroom = 32;
constexpr int kMaxCoordinateExponent =
    (DoubleLimits::max_exponent - 1 - kExponentHeadroom - kProjectionExponentGrowth) / 2;

bool CoordinatesInArithmeticDomain(const EnvelopePoint2d& point) {
  static const double max_coordinate = std::ldexp(1.0, kMaxCoordinateExponent);
  // 有序比较同时排除 NaN 和无穷大。
  return std::abs(point.x) <= max_coordinate && std::abs(point.y) <= max_coordinate;
}

struct Bounds {
  long double lower;
  long double upper;

  bool IsFinite() const { return std::isfinite(lower) && std::isfinite(upper); }
  bool IsZero() const { return lower == 0.0L && upper == 0.0L; }
};

Bounds Enclose(long double lower, long double upper) {
  constexpr auto infinity = std::numeric_limits<long double>::infinity();
  return {std::nextafter(lower, -infinity), std::nextafter(upper, infinity)};
}

Bounds Difference(long double a, long double b) {
  if (a == b) {
    return {0.0L, 0.0L};
  }
  const long double difference = a - b;
  return Enclose(difference, difference);
}

Bounds Product(const Bounds& a, const Bounds& b) {
  if (a.IsZero() || b.IsZero()) {
    return {0.0L, 0.0L};
  }
  const auto [lower, upper] = std::minmax({a.lower * b.lower, a.lower * b.upper,
                                         a.upper * b.lower, a.upper * b.upper});
  return Enclose(lower, upper);
}

enum class Side { kLeft, kRight, kCollinear, kUncertain };

Side ProjectOnEdgeNormal(
    const EnvelopePoint2d& start, const EnvelopePoint2d& end, const EnvelopePoint2d& point) {
  const Bounds edge_x = Difference(end.x, start.x);
  const Bounds edge_y = Difference(end.y, start.y);
  const Bounds offset_x = Difference(point.x, start.x);
  const Bounds offset_y = Difference(point.y, start.y);
  if (!edge_x.IsFinite() || !edge_y.IsFinite() || !offset_x.IsFinite() || !offset_y.IsFinite()) {
    return Side::kUncertain;
  }

  // 将投影原点放在边的端点。向外扩张浮点区间，只有能证明叉积符号时才选侧。
  const Bounds left = Product(edge_x, offset_y);
  const Bounds right = Product(edge_y, offset_x);
  if (!left.IsFinite() || !right.IsFinite()) {
    return Side::kUncertain;
  }
  if (left.lower > right.upper) {
    return Side::kLeft;
  }
  if (left.upper < right.lower) {
    return Side::kRight;
  }
  if (left.IsZero() && right.IsZero()) {
    return Side::kCollinear;
  }
  return Side::kUncertain;
}

bool SamePoint(const EnvelopePoint2d& a, const EnvelopePoint2d& b) {
  return a.x == b.x && a.y == b.y;
}

bool StrictlyBetween(
    const EnvelopePoint2d& middle, const EnvelopePoint2d& first, const EnvelopePoint2d& last) {
  const auto [lo, hi] = first.x != last.x ? std::minmax(first.x, last.x)
                                         : std::minmax(first.y, last.y);
  const double coordinate = first.x != last.x ? middle.x : middle.y;
  return lo < coordinate && coordinate < hi;
}

template <typename Polygon>
Side ConvexInteriorSide(const Polygon& polygon, bool allow_collinear_vertices) {
  if (polygon.size() < 3) {
    return Side::kUncertain;
  }

  // 每条有向边都必须支撑同一个凸边界。有重合顶点、折返或交叉的输入无法通过。
  Side interior = Side::kUncertain;
  for (std::size_t i = 0; i < polygon.size(); ++i) {
    const std::size_t next = (i + 1) % polygon.size();
    const auto& start = polygon[i];
    const auto& end = polygon[next];
    if (SamePoint(start, end)) {
      return Side::kUncertain;
    }
    bool has_interior_point = false;
    for (std::size_t j = 0; j < polygon.size(); ++j) {
      if (j == i || j == next) {
        continue;
      }
      const auto& point = polygon[j];
      const Side side = ProjectOnEdgeNormal(start, end, point);
      if (side == Side::kCollinear) {
        if (!allow_collinear_vertices || SamePoint(point, start) || SamePoint(point, end) ||
            (j == (next + 1) % polygon.size() && !StrictlyBetween(end, start, point))) {
          return Side::kUncertain;
        }
        continue;
      }
      if (side == Side::kUncertain || (interior != Side::kUncertain && side != interior)) {
        return Side::kUncertain;
      }
      interior = side;
      has_interior_point = true;
    }
    if (!has_interior_point) {
      return Side::kUncertain;
    }
  }
  return interior;
}

template <typename Polygon, typename OtherPolygon>
bool HasSeparatingEdge(const Polygon& polygon, Side interior, const OtherPolygon& other) {
  const Side exterior = interior == Side::kLeft ? Side::kRight : Side::kLeft;
  for (std::size_t i = 0; i < polygon.size(); ++i) {
    const auto& start = polygon[i];
    const auto& end = polygon[(i + 1) % polygon.size()];
    // 在该边的法线上，本多边形的投影以 0 为边界。对方顶点全部严格在外侧才分离。
    if (std::all_of(other.begin(), other.end(), [&](const auto& point) {
          return ProjectOnEdgeNormal(start, end, point) == exterior;
        })) {
      return true;
    }
  }
  return false;
}

}  // namespace

bool IsFootprintClearedFromConflictZone(
    const InflatedFootprint& footprint, const ConflictPolygon& conflict_zone) {
  if (!std::all_of(footprint.begin(), footprint.end(), CoordinatesInArithmeticDomain) ||
      !std::all_of(conflict_zone.begin(), conflict_zone.end(), CoordinatesInArithmeticDomain)) {
    return false;
  }

  const Side footprint_interior = ConvexInteriorSide(footprint, false);
  const Side conflict_interior = ConvexInteriorSide(conflict_zone, true);
  return footprint_interior != Side::kUncertain && conflict_interior != Side::kUncertain &&
         (HasSeparatingEdge(footprint, footprint_interior, conflict_zone) ||
          HasSeparatingEdge(conflict_zone, conflict_interior, footprint));
}

}  // namespace robot_tasks
