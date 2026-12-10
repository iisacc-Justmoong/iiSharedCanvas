#pragma once

#include "Document/Document.h"
#include "iiSharedCanvas/Export.h"

#include <span>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iiSharedCanvas {

// World-space axis-aligned bounds supplied by the caller. Width and height
// may be zero, but all coordinates and edges must be finite.
struct LayerBounds { double x=0, y=0, width=0, height=0; };
// A stable layer identifier and its externally computed world-space bounds.
struct LayerGeometry { std::string id; LayerBounds bounds; };
// A detached world-space displacement. The caller controls its application.
struct LayerOffset { std::string id; double x=0, y=0; };
// Immutable-by-convention calculation result; error is empty on success.
struct LayerLayoutResult {
    std::vector<LayerOffset> offsets;
    std::string error;
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// Reverse exchanges selected sibling positions while leaving unselected rows
// fixed. Existing numeric values stay stable for native and Python clients.
enum class LayerArrangement { Forward, Backward, Front, Back, Reverse };
enum class LayerAlignment { Left, Center, Right, Top, Middle, Bottom };
enum class LayerAxis { Horizontal, Vertical };
enum class LayerDistribution { Centers, Gaps };

// Detached bottom-to-top order. It neither owns nor mutates the document.
struct LayerArrangementResult {
    std::vector<std::string> order;
    std::string error;
    // Empty-group anchors may also change. When present, the caller must
    // publish this detached value atomically with order as one history edit.
    std::optional<SelectionLayerRelations> relations;
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// Return direct child row IDs in bottom-to-top order, including empty groups.
// The caller supplies a validated immutable document and owns the result.
// Invalid parents or unresolvable anchors return an empty result.
[[nodiscard]] IISHAREDCANVAS_EXPORT std::vector<std::string> layerGroupChildren(
    const Document &document,std::string_view parent);

// Computes a stable layer-order plan from borrowed document state. Selection
// IDs may denote layers or groups, including empty groups; each selected group
// moves as one indivisible unit. Direct scopes are arranged independently;
// Reverse exchanges only selected sibling slots within each direct scope.
// The caller keeps the input unchanged for the call and owns publication.
// Results that violate group, clipping or structural-lock contracts are errors.
class IISHAREDCANVAS_EXPORT LayerArrangementPlanner final {
public:
    [[nodiscard]] LayerArrangementResult operator()(const Document &document,
        std::span<const std::string> selected, LayerArrangement action) const;
};

// Calculates displacements relative to a caller-supplied reference rectangle.
// It has no document authority or retained state and may run concurrently on
// independently controlled inputs. Invalid values return an error and no plan.
class IISHAREDCANVAS_EXPORT LayerAlignmentSolver final {
public:
    [[nodiscard]] LayerLayoutResult operator()(std::span<const LayerGeometry> layers,
        LayerBounds reference, LayerAlignment alignment) const;
};

// Calculates equal center distances or equal empty gaps while fixing the two
// outer layers. Equal coordinates preserve input order; output follows input order.
class IISHAREDCANVAS_EXPORT LayerDistributionSolver final {
public:
    [[nodiscard]] LayerLayoutResult operator()(std::span<const LayerGeometry> layers,
        LayerAxis axis, LayerDistribution distribution) const;
};

} // namespace iiSharedCanvas
