#pragma once

#include "Document/Document.h"
#include "iiSharedCanvas/Export.h"

#include <cstddef>
#include <expected>
#include <span>
#include <string_view>
#include <vector>

namespace iiSharedCanvas {

// The caller owns the finite canvas and explicit rectangles throughout this
// synchronous request. Rectangles are half-open document-coordinate regions;
// the explicit work allowance bounds allocation and geometry operations.
struct LayerSliceLayoutRequest {
    CanvasRegion canvas;
    std::span<const CanvasRegion> occupied;
    std::size_t maximumWorkItems = 0;
};

// Computes a deterministic, non-overlapping partition of the unoccupied
// canvas. It retains no inputs, accesses no resources, and may run concurrently
// with other calls whose borrowed inputs are not being mutated. Invalid or
// over-budget requests fail without returning a partial partition.
class IISHAREDCANVAS_EXPORT LayerSliceLayout final {
public:
    [[nodiscard]] std::expected<std::vector<CanvasRegion>, std::string_view>
    execute(const LayerSliceLayoutRequest &) const;
};
} // namespace iiSharedCanvas
