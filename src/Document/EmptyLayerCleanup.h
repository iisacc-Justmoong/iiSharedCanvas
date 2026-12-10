#pragma once
#include "Document/Document.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace iiSharedCanvas {
// Explicit scan and relationship budgets; zero grants no work authority.
struct EmptyLayerCleanupLimits final {
    std::size_t maximumLayers=0,maximumGroups=0;
    std::uint64_t maximumPixels=0,maximumRelationships=0;
};
struct EmptyLayerCleanupPlan final {
    std::uint64_t sourceRevision=0;
    std::vector<std::string> layers,groups;
    std::uint64_t inspectedPixels=0;
};
struct EmptyLayerCleanupResult final {
    EmptyLayerCleanupPlan plan;
    std::string error;
    [[nodiscard]] bool ok() const noexcept {return error.empty();}
};
// Proposes empty artwork and empty groups without modifying the document.
// Locked or linked layers, live video/3D sources, and clipping chains are
// retained, as are otherwise-empty groups with an authored mask. Every keyed
// frame is considered, including hidden layers; raster
// pixels are empty only when their alpha is zero. Vector geometry is empty only
// when it has no paths. The caller owns publication and revision rechecks.
class IISHAREDCANVAS_EXPORT EmptyLayerCleanup final {
public:
    [[nodiscard]] EmptyLayerCleanupResult execute(const Document&,const EmptyLayerCleanupLimits&) const;
};
} // namespace iiSharedCanvas
