#pragma once
#include "Document/Document.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace iiSharedCanvas {
enum class AppearanceBakeKind : std::uint8_t { Masks, Effects };

// All budgets belong to the calling document owner. Pixels cover every output
// frame, bytes bound each detached input, and work bounds vector/mask sampling.
// Zero grants no authority. No path, thread, or system resource is accessed.
struct AppearanceBakeLimits final {
    std::size_t maximumLayers=0;
    std::uint64_t maximumFrames=0, maximumPixels=0, maximumInputBytes=0, maximumWork=0;
};
struct AppearanceBakeFrame final {
    FrameIndex frame=0;
    ::RasterLayer pixels;
};
// Each replacement retains the original layer identity and order. Pixel
// frames use one common world-space grid; properties map it back to its owning
// artboard and retain visibility, opacity animation, blending and clipping.
struct AppearanceBakeLayer final {
    std::string layerId;
    LayerProperties properties;
    bool animated=false;
    std::vector<AppearanceBakeFrame> frames;
};
struct AppearanceBakeResult final {
    std::uint64_t sourceRevision=0;
    std::vector<AppearanceBakeLayer> layers;
    std::vector<std::string> lockedLayers;
    std::string error;
    [[nodiscard]] bool ok() const noexcept {return error.empty();}
};
// Prepare an independent batch from a borrowed, validated document. Hidden
// artwork is included, direct or inherited locks are respected, and no layer
// is published until the owner accepts the entire proposal. Masks includes
// filter masks and ordered mask stacks; Effects also bakes dependent masks and
// filters, matching a styled layer merged into an empty raster. Group masks
// remain group-owned. A failed allocation, unsupported backdrop-dependent
// source, or exhausted caller budget yields no partial proposal.
class IISHAREDCANVAS_EXPORT AppearanceBake final {
public:
    [[nodiscard]] AppearanceBakeResult execute(const Document&,AppearanceBakeKind,const AppearanceBakeLimits&) const;
};

// An identity-preserving structural proposal. It owns replacement layers,
// frame keys and new rasters; the caller retains the original document and
// controls the single publication/history transaction.
struct AppearanceBakeCommitPlan final {
    std::uint64_t sourceRevision=0;
    std::vector<Layer> layers;
    std::vector<Frame> frames;
    std::vector<RasterAsset> addedAssets;
    std::vector<std::string> removedAssets;
    std::string error;
    [[nodiscard]] bool ok() const noexcept {return error.empty();}
};
// Materialization allocates deterministic new IDs under a caller-provided
// prefix, protects all remaining content/mask/work-path/pattern references,
// and never mutates the source. The owner must still reject a stale revision.
class IISHAREDCANVAS_EXPORT AppearanceBakeMaterializer final {
public:
    [[nodiscard]] AppearanceBakeCommitPlan execute(const Document&,AppearanceBakeResult,std::string prefix) const;
};
} // namespace iiSharedCanvas
