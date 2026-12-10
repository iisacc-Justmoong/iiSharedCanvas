#pragma once

#include "Document.h"
#include "iiSharedCanvas/Export.h"
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace iiSharedCanvas {

// A single source-order edit; no operation alters the owned video pixels.
enum class VideoSourceFrameOperation : std::uint8_t { insertBlank, duplicate, remove };

// Detached planned values. The orchestrating owner must keep its borrowed
// input document unchanged until it validates and publishes these values.
struct VideoSourceFrameEditPlan final {
    // Explicit preconditions keep a detached plan from applying to another
    // revision, source, exposure, or frame-rate interpretation.
    std::uint64_t sourceRevision = 0;
    std::string layerId;
    std::string sourceAssetId;
    FrameRate sourceFrameRate{};
    std::size_t sourceFrameCount = 0;
    Timeline sourceTimeline{};
    std::optional<LayerFrameRange> sourceRange;
    VideoPlayback sourcePlayback;
    std::vector<std::optional<FrameIndex>> frames;
    std::vector<VideoFrameOverride> editedFrames;
    LayerFrameRange range{};
    FrameIndex timelineFrameCount = 0;
};
struct VideoSourceFrameEditResult final {
    VideoSourceFrameEditPlan plan;
    std::string error;
    [[nodiscard]] bool ok() const noexcept { return error.empty(); }
};

// A stateless, synchronous planner borrowing only the explicitly supplied
// immutable document. The caller owns synchronization, the document lifetime,
// the entry budget and all subsequent publication or undo transactions.
class IISHAREDCANVAS_EXPORT VideoSourceFramePlanner final {
public:
    // Materialize only source indices, never video pixels. A transparent index
    // is nullopt. Invalid media, locks, exposure, budget or overflow returns
    // an owned error and leaves both the source document and history intact.
    [[nodiscard]] VideoSourceFrameEditResult execute(const Document &document,
        std::string_view layerId, VideoSourceFrameOperation operation, FrameIndex frame,
        std::size_t maximumFrameEntries) const;
};
} // namespace iiSharedCanvas
