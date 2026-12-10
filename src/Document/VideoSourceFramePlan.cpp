#include "VideoSourceFramePlan.h"
#include "CanvasSampling.h"
#include "Validation/Validation.h"
#include <algorithm>
#include <limits>
#include <new>

namespace iiSharedCanvas {

VideoSourceFrameEditResult VideoSourceFramePlanner::execute(const Document &document,
    std::string_view layerId, VideoSourceFrameOperation operation, FrameIndex frame,
    std::size_t maximumFrameEntries) const
{
    const auto fail=[](const char *message) { return VideoSourceFrameEditResult{{},message}; };
    if (operation!=VideoSourceFrameOperation::insertBlank && operation!=VideoSourceFrameOperation::duplicate &&
        operation!=VideoSourceFrameOperation::remove) return fail("Unknown video frame operation");
    try {
        if (!document.timeline.frameCount || !validate(document).ok()) return fail("Invalid source document");
        const std::string id(layerId);
        const auto *layer=findVideoLayer(document,id);
        if (!layer) return fail("Select one source video layer");
        const auto *source=std::get_if<StaticSource>(&layer->source);
        const auto *asset=source ? findVideoAsset(document,source->assetId) : nullptr;
        if (!asset) return fail("The source video asset is unavailable");
        if (document.relations.locks.effective(document,id)!=LayerLock::None)
            return fail("Unlock the source video layer");
        const auto range=layer->properties.frameRange.value_or(LayerFrameRange{0,document.timeline.frameCount-1});
        if (frame<range.firstFrame || frame>range.lastFrame) return fail("Frame is outside the source video exposure");
        if (operation==VideoSourceFrameOperation::remove && range.firstFrame==range.lastFrame)
            return fail("A source video layer must retain one frame");
        const auto count=std::uint64_t(range.lastFrame)-range.firstFrame+1;
        const bool inserting=operation!=VideoSourceFrameOperation::remove;
        const auto finalCount=count+(inserting ? 1U : 0U)-(inserting ? 0U : 1U);
        if (finalCount>maximumFrameEntries || count>maximumFrameEntries ||
            (inserting && std::uint64_t(range.lastFrame)+2>std::numeric_limits<FrameIndex>::max()))
            return fail("The source video frame mapping exceeds its budget");
        VideoSourceFrameEditPlan result;
        result.sourceRevision=document.authorship.revision();
        result.layerId=id;
        result.sourceAssetId=source->assetId;
        result.sourceFrameRate=asset->frameRate;
        result.sourceFrameCount=asset->frames.size();
        result.sourceTimeline=document.timeline;
        result.sourceRange=layer->properties.frameRange;
        result.sourcePlayback=layer->playback;
        result.frames.reserve(static_cast<std::size_t>(finalCount));
        for (std::uint64_t position=range.firstFrame;position<=range.lastFrame;++position)
            result.frames.push_back(videoFrameIndexAt(document,*layer,static_cast<FrameIndex>(position)));
        const auto offset=static_cast<std::size_t>(frame-range.firstFrame);
        if (operation==VideoSourceFrameOperation::insertBlank)
            result.frames.insert(result.frames.begin()+offset,std::nullopt);
        else if (operation==VideoSourceFrameOperation::duplicate) {
            const auto value=result.frames[offset];
            result.frames.insert(result.frames.begin()+offset+1,value);
        } else result.frames.erase(result.frames.begin()+offset);
        // Edits follow their display frames. Duplicates initially share an
        // immutable raster and the next paint operation detaches the target.
        result.editedFrames.reserve(layer->playback.editedFrames.size()+1);
        for (const auto &entry:layer->playback.editedFrames) {
            if (operation==VideoSourceFrameOperation::insertBlank) {
                result.editedFrames.push_back({FrameIndex(entry.offset+(entry.offset>=offset)),entry.assetId});
            } else if (operation==VideoSourceFrameOperation::duplicate) {
                result.editedFrames.push_back({FrameIndex(entry.offset+(entry.offset>offset)),entry.assetId});
                if (entry.offset==offset) result.editedFrames.push_back({FrameIndex(entry.offset+1),entry.assetId});
            } else if (entry.offset!=offset) {
                result.editedFrames.push_back({FrameIndex(entry.offset-(entry.offset>offset)),entry.assetId});
            }
        }
        result.range=range;
        if (inserting) ++result.range.lastFrame; else --result.range.lastFrame;
        result.timelineFrameCount=inserting
            ? std::max(document.timeline.frameCount,FrameIndex(result.range.lastFrame+1))
            : document.timeline.frameCount;
        return {std::move(result),{}};
    } catch (const std::bad_alloc &) {
        return fail("Insufficient memory to plan source video frames");
    }
}
} // namespace iiSharedCanvas
