#pragma once
#include "Document/ShapeCombinationPlan.h"
#include <cstddef>
#include <cstdint>

namespace iiSharedCanvas {
// Explicit output and complexity allowances for a destructive shape merge.
// Curves and Boolean intersections are approximated on a bounded integer grid
// in result coordinates; callers choose the tolerance and publish the result.
struct ShapeMergeLimits final {
    double curveTolerance=0;
    std::size_t maximumSegments=0,maximumNodes=0;
    std::uint64_t maximumOverlayWork=0;
    std::uint32_t maximumSubdivisionDepth=0;
};
struct ShapeMergeRequest final {const VectorAsset& asset;ShapeMergeLimits limits;};
// Evaluate one compound Boolean expression into editable filled vector paths.
// The source is borrowed until return and never changed. Unrepresentable
// coordinates, exhausted budgets and empty results fail without partial output;
// self-intersecting contours use even-odd fill. Curves are not retained exactly.
class IISHAREDCANVAS_EXPORT ShapeMerge final {
public:
    [[nodiscard]] ShapeCombinationResult execute(const ShapeMergeRequest&) const;
};
} // namespace iiSharedCanvas
