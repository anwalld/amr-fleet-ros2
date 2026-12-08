#pragma once

#include <array>
#include <vector>

namespace robot_tasks {

struct EnvelopePoint2d {
  double x;
  double y;
};

using InflatedFootprint = std::array<EnvelopePoint2d, 4>;
using ConflictPolygon = std::vector<EnvelopePoint2d>;

// 两组顶点在同一坐标系内，分别按顺时针或逆时针沿边界排列，首点不重复。
// 矩形四角已包含定位误差膨胀、后悬及外摆。仅在证明当前足迹严格分离时返回 true。
// SAT 算术域要求每个坐标有限且绝对值不超过 2^492，给 binary64 中间运算保留指数余量。
bool IsFootprintClearedFromConflictZone(
    const InflatedFootprint& footprint, const ConflictPolygon& conflict_zone);

}  // namespace robot_tasks
