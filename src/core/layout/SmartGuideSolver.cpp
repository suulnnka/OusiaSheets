#include "core/layout/SmartGuideSolver.h"

#include <array>
#include <cmath>

namespace ousia::core {

namespace {

// One dimension of the snapping problem: three markers of the moving object
// (start, centre, end) against the markers of every other object.
struct AxisSnap {
    double delta = 0.0;
    bool snapped = false;
    std::vector<double> guides; // positions in scene coordinates
};

AxisSnap snapAxis(const std::array<double, 3>& moving, const std::vector<double>& targets, double tolerance)
{
    AxisSnap result;
    double best = tolerance;
    for (const double marker : moving) {
        for (const double target : targets) {
            const double distance = std::fabs(target - marker);
            if (distance <= best) {
                // Prefer the closest marker; ties keep the earlier match.
                if (!result.snapped || distance < best) {
                    best = distance;
                    result.delta = target - marker;
                    result.snapped = true;
                }
                result.guides.push_back(target);
            }
        }
    }
    return result;
}

void collectMarkers(const Rect& rect, std::vector<double>& x, std::vector<double>& y)
{
    x.push_back(rect.x);
    x.push_back(rect.x + rect.width / 2.0);
    x.push_back(rect.right());
    y.push_back(rect.y);
    y.push_back(rect.y + rect.height / 2.0);
    y.push_back(rect.bottom());
}

} // namespace

SnapResult SmartGuideSolver::solve(const Rect& moving, const std::vector<Rect>& others, double tolerance)
{
    std::vector<double> targetsX;
    std::vector<double> targetsY;
    targetsX.reserve(others.size() * 3);
    targetsY.reserve(others.size() * 3);
    for (const auto& other : others) {
        collectMarkers(other, targetsX, targetsY);
    }
    const std::array<double, 3> markersX{moving.x, moving.x + moving.width / 2.0, moving.right()};
    const std::array<double, 3> markersY{moving.y, moving.y + moving.height / 2.0, moving.bottom()};

    SnapResult result;
    const AxisSnap horizontal = snapAxis(markersX, targetsX, tolerance);
    const AxisSnap vertical = snapAxis(markersY, targetsY, tolerance);
    result.dx = horizontal.delta;
    result.dy = vertical.delta;
    result.snappedX = horizontal.snapped;
    result.snappedY = vertical.snapped;
    result.verticalGuides = horizontal.guides;
    result.horizontalGuides = vertical.guides;
    return result;
}

double SmartGuideSolver::equalSpacingGap(const Rect& left, const Rect& moving, const Rect& right, double tolerance)
{
    const double leftGap = moving.x - left.right();
    const double rightGap = right.x - moving.right();
    if (leftGap < 0.0 || rightGap < 0.0 || std::fabs(leftGap - rightGap) > tolerance) {
        return -1.0;
    }
    return leftGap;
}

} // namespace ousia::core
