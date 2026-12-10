#pragma once
#include "Document/Document.h"
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>

namespace iiSharedCanvas {
// All limits and the alpha threshold are supplied by the caller. Pixels and
// output coordinates are raster-local; the owner decides the document origin.
struct AlphaPathTraceLimits final {
    std::uint8_t minimumAlpha=0;
    std::size_t maximumPixels=0,maximumEdges=0,maximumCommands=0;
};
struct AlphaPathTraceRequest final {
    const RasterLayer& raster;
    std::string assetId;
    AlphaPathTraceLimits limits;
};
struct AlphaPathTraceResult final {
    std::optional<VectorAsset> asset;
    std::string error;
    [[nodiscard]] bool ok() const noexcept {return asset.has_value() && error.empty();}
};
// Trace pixel-cell boundaries into one editable even-odd vector path. Every
// component and hole is a closed subpath; diagonally touching components
// remain separate. Input is borrowed only during this synchronous, pure call.
// Budgets bound pixel scanning, edge storage and output; failures return no
// partially publishable asset. No filesystem or global state is accessed.
class IISHAREDCANVAS_EXPORT AlphaPathTrace final {
public:
    [[nodiscard]] AlphaPathTraceResult execute(const AlphaPathTraceRequest&) const;
};
} // namespace iiSharedCanvas
