#pragma once

#include "core/model/CanvasObject.h"

#include <vector>

namespace ousia::core {

// Result of snapping a dragged rectangle to its neighbours.
struct SnapResult {
    // Adjustment to apply to the dragged rectangle.
    double dx = 0.0;
    double dy = 0.0;
    bool snappedX = false;
    bool snappedY = false;
    // x positions of vertical guide lines and y positions of horizontal ones.
    std::vector<double> verticalGuides;
    std::vector<double> horizontalGuides;
};

// Smart alignment guides (PRD 3.1): while an object is dragged, its edges and
// centre snap to the edges/centres of other objects within a tolerance.
class SmartGuideSolver {
public:
    // *moving* is the proposed rectangle; *others* are the stationary ones.
    // Tolerance is in scene units (already zoom independent).
    static SnapResult solve(const Rect& moving, const std::vector<Rect>& others, double tolerance);

    // Equal-distribution check: returns the gap width when the moving
    // rectangle is centred between *left* and *right* with (nearly) equal
    // spacing, otherwise a negative value.
    static double equalSpacingGap(const Rect& left, const Rect& moving, const Rect& right, double tolerance);
};

} // namespace ousia::core
