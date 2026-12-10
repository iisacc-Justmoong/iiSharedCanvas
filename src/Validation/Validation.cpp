#include "Validation/Validation.h"
#include "Bitmap/BitmapProcessing.h"
#include "Document/LayerMaskValidation_p.hpp"
#include "Document/ShapeCombinationPlan.h"
#include <iiSDKCore/Core/Text/Utf8.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace iiSharedCanvas {

namespace {

void addIssue(ValidationResult &result,
              ValidationCode code,
              std::string path,
              std::string message)
{
    result.issues.push_back({code, std::move(path), std::move(message)});
}

bool isFinite(Point point) noexcept
{
    return std::isfinite(point.x) && std::isfinite(point.y);
}

bool isFinite(const PathCommand &command) noexcept
{
    return std::visit([](const auto &value) {
        using Command = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Command, MoveTo>
                      || std::is_same_v<Command, LineTo>) {
            return isFinite(value.point);
        } else if constexpr (std::is_same_v<Command, QuadraticTo>) {
            return isFinite(value.control) && isFinite(value.end);
        } else if constexpr (std::is_same_v<Command, CubicTo>) {
            return isFinite(value.control1)
                && isFinite(value.control2)
                && isFinite(value.end);
        } else {
            return true;
        }
    }, command);
}

bool hasFiniteTransform(const AffineTransform &transform) noexcept
{
    return std::isfinite(transform.m11)
        && std::isfinite(transform.m12)
        && std::isfinite(transform.m21)
        && std::isfinite(transform.m22)
        && std::isfinite(transform.translationX)
        && std::isfinite(transform.translationY);
}

bool isSupportedLayerBlendMode(RasterBlendMode blendMode) noexcept
{
    return blendMode != RasterBlendMode::DestinationOut
        && static_cast<unsigned>(blendMode) <= static_cast<unsigned>(RasterBlendMode::Dissolve);
}

bool unitValue(double value) { return std::isfinite(value) && value >= 0 && value <= 1; }

// Structural checks deliberately do not interpret ICC color transforms. The
// caller's color manager validates profile compatibility before publication.
bool validProfileBytes(const DocumentColorProfile &profile) noexcept
{
    const auto &b=profile.bytes;
    if (profile.id.empty() || b.size()<132 || b.size()>64U*1024U*1024U ||
        b[36]!='a' || b[37]!='c' || b[38]!='s' || b[39]!='p') return false;
    const auto declared=(std::uint32_t(b[0])<<24)|(std::uint32_t(b[1])<<16)|(std::uint32_t(b[2])<<8)|b[3];
    return declared>=132 && declared<=b.size();
}
std::string nativeColorError(const Document &document,const RasterAsset &asset)
{
    if (!asset.nativeColor) return {};
    if (!document.colorEncoding || document.formatVersion.minor<42 || asset.scene3D)
        return "native raster channels require a document color encoding and ordinary raster content";
    const auto &encoding=*document.colorEncoding;
    const auto &native=*asset.nativeColor;
    const auto channels=documentColorChannels(encoding);
    const auto width=encoding.depth==DocumentSampleDepth::U8 ? 1U : encoding.depth==DocumentSampleDepth::U16 ? 2U : 4U;
    const auto count=asset.pixels.pixels.size();const auto stride=std::size_t(channels+unsigned(native.alpha))*width;
    if (!channels || native.preview!=asset.pixels.pixels || (stride && count>std::numeric_limits<std::size_t>::max()/stride) ||
        native.samples.size()!=count*stride)
        return "native channels and their exact RGB preview must remain synchronized";
    if (encoding.depth==DocumentSampleDepth::F32) {
        static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
        for (std::size_t p=0;p<count;++p) for (unsigned c=0;c<channels+unsigned(native.alpha);++c) {
            const auto at=p*stride+std::size_t(c)*4;
            const auto bits=std::uint32_t(native.samples[at])|(std::uint32_t(native.samples[at+1])<<8)|
                (std::uint32_t(native.samples[at+2])<<16)|(std::uint32_t(native.samples[at+3])<<24);
            const auto value=std::bit_cast<float>(bits);
            if (!std::isfinite(value) || (c==channels && (value<0 || value>1)))
                return "native float samples must be finite and alpha must be in [0,1]";
        }
    }
    // Alpha never undergoes an ICC transform. Its display byte must equal the
    // rounded native value, otherwise an apparently synchronized preview could
    // silently change transparency when a color-aware editor opens the asset.
    for (std::size_t p=0;p<count;++p) {
        unsigned alpha=255;
        if (native.alpha) {
            const auto at=p*stride+std::size_t(channels)*width;
            if (width==1) alpha=native.samples[at];
            else if (width==2) {
                const auto value=unsigned(native.samples[at])|(unsigned(native.samples[at+1])<<8);
                alpha=(value*255U+32767U)/65535U;
            } else {
                const auto bits=std::uint32_t(native.samples[at])|(std::uint32_t(native.samples[at+1])<<8)|
                    (std::uint32_t(native.samples[at+2])<<16)|(std::uint32_t(native.samples[at+3])<<24);
                const auto value=std::bit_cast<float>(bits);
                if (!std::isfinite(value) || value<0 || value>1) return "native alpha is invalid";
                alpha=static_cast<unsigned>(std::lround(double(value)*255));
            }
        }
        if ((native.preview[p]>>24)!=alpha) return "native alpha and preview transparency differ";
    }
    return {};
}

// A high-depth mask can be persisted only with a grayscale preview whose RGB
// quantizes each independent sample. Alpha remains an independent channel.
// This catches stale bitmap edits
// before a document, history entry or renderer consumes them.
std::string nativeMaskError(const Document &document,const RasterAsset &asset)
{
    if (!asset.nativeMask) return {};
    if (document.formatVersion.minor<43 || asset.scene3D || asset.nativeColor)
        return "native mask coverage requires format 1.43 and an independent raster";
    const auto &mask=*asset.nativeMask;
    const auto width=mask.depth==DocumentSampleDepth::U8 ? 1U :
        mask.depth==DocumentSampleDepth::U16 ? 2U : mask.depth==DocumentSampleDepth::F32 ? 4U : 0U;
    const auto count=asset.pixels.pixels.size();
    if (!width || count>std::numeric_limits<std::size_t>::max()/width ||
        mask.samples.size()!=count*width || mask.preview!=asset.pixels.pixels)
        return "native mask coverage and its preview must have identical extents";
    for (std::size_t i=0;i<count;++i) {
        const auto value=nativeMaskCoverageAt(mask,i);
        if (!value) return "native mask coverage must be finite and in [0,1]";
        const auto gray=std::uint32_t(std::lround(*value*255));
        if ((mask.preview[i]&0x00ffffffU)!=gray*0x010101U)
            return "native mask preview RGB must be the rounded grayscale coverage";
    }
    return {};
}

using detail::validateLayerMask;

std::string validateAppearance(const Document &document, const Layer &layer, std::size_t index)
{
    const auto &p = layerProperties(layer);
    const auto &a = p.appearance;
    if (layerRole(layer) != LayerRole::Artwork && a != LayerAppearance{})
        return "conditioning layers cannot own artwork appearance operations";
    if (!unitValue(a.fillOpacity)) return "fill opacity must be in [0,1]";
    if (!a.styles.effects.empty() && document.formatVersion.minor<25) return "layer styles require format 1.25";
    if (auto error=validateLayerStyleStack(a.styles); !error.empty()) return error;
    // Validate every referenced source, including static or keyed content
    // outside the layer's current visible frame range. Frame-range edits must
    // never expose a source combination that the renderer cannot evaluate.
    const auto allSources=[&](const auto &predicate) {
        if (const auto *source=staticLayerSource(layer)) return predicate(findAsset(document,source->assetId));
        if (keyframedLayerSource(layer)) for (const auto &frame:document.frames)
            for (const auto &key:frame.keyframes)
                if (key.layerId==p.id && !predicate(findAsset(document,key.assetId))) return false;
        return true;
    };
    const auto adjustmentAllowed=[&](const Asset *asset) {
        return !asset || !std::holds_alternative<AdjustmentLayerContent>(*asset) ||
            (a.styles.effects.empty() && a.filters.empty() && !a.clippedToBelow && !a.blendIf &&
             p.blendMode==RasterBlendMode::SourceOver);
    };
    const bool needsAdjustmentCheck=!a.styles.effects.empty() || !a.filters.empty() || a.clippedToBelow ||
                                    a.blendIf.has_value() || p.blendMode!=RasterBlendMode::SourceOver;
    if (needsAdjustmentCheck && !allSources(adjustmentAllowed))
        return "adjustments currently require normal blend and cannot own filters, clipping or styles";
    if (a.filters.size() > 64) return "a layer cannot contain more than 64 filters";
    if (auto error = validateLayerMask(document, a.rasterMask, false); !error.empty()) return error;
    if (auto error = validateLayerMask(document, a.vectorMask, true); !error.empty()) return error;
    if (auto error = validateLayerMask(document, a.filterMask, false); !error.empty()) return error;
    if (a.maskStack.size() > 4096) return "mask stack exceeds 4096 operands";
    std::unordered_set<std::string> maskIds;
    for (const auto &entry : a.maskStack) {
        if (entry.id.empty() || !maskIds.insert(entry.id).second) return "mask stack IDs must be nonempty and unique";
        if (static_cast<unsigned>(entry.combine) > static_cast<unsigned>(MaskCombineMode::Replace))
            return "unknown mask stack combination";
        const auto *asset = findAsset(document, entry.mask.assetId);
        const bool vector = asset && std::holds_alternative<VectorAsset>(*asset);
        if (auto error = validateLayerMask(document, entry.mask, vector); !error.empty()) return error;
    }
    for (const auto &filter : a.filters) {
        if (!unitValue(filter.opacity) || !isSupportedLayerBlendMode(filter.blendMode))
            return "filter opacity and blend mode must be supported";
        const auto error = std::visit([](const auto &operation) {
            if constexpr (std::is_same_v<std::decay_t<decltype(operation)>, RasterEffect>)
                return validateRasterEffect(operation);
            else return validateColorAdjustment(operation);
        }, filter.operation);
        if (!error.empty()) return error;
    }
    if (!a.filters.empty()) {
        const auto checkSource = [&](const Asset *asset) {
            if (!asset) return true; // Missing source is reported by the source validator.
            if (const auto *raster = std::get_if<RasterAsset>(asset))
                return std::uint64_t(raster->pixels.width) * raster->pixels.height <= 67108864;
            if (const auto *vector = std::get_if<VectorAsset>(asset))
                return std::uint64_t(vector->viewport.width) * vector->viewport.height <= 67108864;
            if (const auto *fill = std::get_if<FillLayerContent>(asset))
                return std::uint64_t(fill->extent.width) * fill->extent.height <= 67108864;
            return std::holds_alternative<VideoAsset>(*asset);
        };
        if (!allSources(checkSource)) return "filters require bounded raster, fill, vector or video content at every keyframe";
    }
    if (a.blendIf) {
        const auto rangeValid = [](const BlendIfRange &r) {
            return unitValue(r.black) && unitValue(r.blackFade) && unitValue(r.whiteFade)
                && unitValue(r.white) && r.black <= r.blackFade && r.blackFade <= r.whiteFade && r.whiteFade <= r.white;
        };
        if (static_cast<unsigned>(a.blendIf->channel) > static_cast<unsigned>(BlendIfChannel::Blue)
            || !rangeValid(a.blendIf->source) || !rangeValid(a.blendIf->backdrop))
            return "Blend If split ranges must be ordered within [0,1]";
    }
    if (a.clippedToBelow) {
        bool base = false;
        while (index > 0) {
            const auto &candidate = document.layers[--index];
            if (layerRole(candidate) != LayerRole::Artwork || layerProperties(candidate).artboardId != p.artboardId) continue;
            if (document.relations.groups.groupOf(layerProperties(candidate).id) != document.relations.groups.groupOf(p.id)) break;
            base = !layerProperties(candidate).appearance.clippedToBelow;
            if (base) {
                const auto isAdjustment=[&](const std::string &id) {
                    const auto *asset=findAsset(document,id);
                    return asset && std::holds_alternative<AdjustmentLayerContent>(*asset);
                };
                if (const auto *source=staticLayerSource(candidate); source && isAdjustment(source->assetId))
                    return "adjustment layers cannot be clipping bases";
                if (keyframedLayerSource(candidate)) for (const auto &frame:document.frames)
                    for (const auto &key:frame.keyframes)
                        if (key.layerId==layerProperties(candidate).id && isAdjustment(key.assetId))
                            return "adjustment layers cannot be clipping bases";
                break;
            }
        }
        if (!base) return "clipped layer requires a base in the same artboard and group composition";
    }
    return {};
}

void validateRasterAsset(const RasterAsset &asset,
                         std::size_t index,
                         ValidationResult &result)
{
    const std::string path = "assets[" + std::to_string(index) + "]";
    const bool hasPositiveExtent = asset.pixels.width > 0 && asset.pixels.height > 0;
    const std::uint64_t expectedSize = hasPositiveExtent
        ? static_cast<std::uint64_t>(asset.pixels.width)
            * static_cast<std::uint64_t>(asset.pixels.height)
        : 0;
    if (!hasPositiveExtent
        || expectedSize != static_cast<std::uint64_t>(asset.pixels.pixels.size())) {
        addIssue(result, ValidationCode::InvalidRasterAsset, path,
                 "raster extent must be positive and match its ARGB pixel count");
    }
}

bool validChunkSize(std::int32_t chunkSize) noexcept
{
    return chunkSize >= 32 && chunkSize <= 4096
        && (chunkSize & (chunkSize - 1)) == 0;
}

void validateVideoAsset(const Document &document, const VideoAsset &asset,
                        std::size_t index, ValidationResult &result)
{
    const std::string path = "assets[" + std::to_string(index) + "]";
    if (document.formatVersion.minor < 6) {
        addIssue(result, ValidationCode::UnsupportedFormatVersion, path, "video assets require format 1.6");
    }
    if (!asset.frameRate.numerator || !asset.frameRate.denominator || asset.frames.empty()
        || asset.frames.size() > std::numeric_limits<FrameIndex>::max()) {
        addIssue(result, ValidationCode::InvalidVideoAsset, path,
                 "video requires a positive rational rate and a nonempty uint32-sized frame sequence");
    }
    for (std::size_t frame = 0; frame < asset.frames.size(); ++frame) {
        const auto &pixels = asset.frames[frame];
        if (pixels.width <= 0 || pixels.height <= 0
            || std::uint64_t(pixels.width) * std::uint64_t(pixels.height) != pixels.pixels.size()
            || pixels.width != asset.frames.front().width || pixels.height != asset.frames.front().height) {
            addIssue(result, ValidationCode::InvalidVideoAsset, path + ".frames[" + std::to_string(frame) + "]",
                     "video frames must have equal positive extents and complete ARGB pixel storage");
        }
    }
}

void validateMotion(const Document &document, const LayerProperties &properties,
                    const std::string &path, ValidationResult &result)
{
    if (!properties.motion.empty() && document.formatVersion.minor < 6) {
        addIssue(result, ValidationCode::UnsupportedFormatVersion, path, "motion requires format 1.6");
    }
    for (std::size_t index = 0; index < properties.motion.size(); ++index) {
        const auto &key = properties.motion[index];
        const auto &value = key.value;
        if (key.frame >= document.timeline.frameCount
            || (index && properties.motion[index - 1].frame >= key.frame)
            || !isFinite(value.position) || !isFinite(value.scale) || !isFinite(value.anchor)
            || !std::isfinite(value.rotationDegrees) || !std::isfinite(value.opacity)
            || value.opacity < 0 || value.opacity > 1
            || (key.interpolation != MotionInterpolation::Hold && key.interpolation != MotionInterpolation::Linear
                && key.interpolation != MotionInterpolation::SmoothStep)) {
            addIssue(result, ValidationCode::InvalidMotion, path + ".motion[" + std::to_string(index) + "]",
                     "motion keys require ordered timeline frames, finite values, opacity in [0,1] and supported interpolation");
        }
    }
}

void validateChunkedRasterAsset(const Document &document,
                                const ChunkedRasterAsset &asset,
                                std::size_t index,
                                ValidationResult &result)
{
    const std::string path = "assets[" + std::to_string(index) + "]";
    if (document.formatVersion.minor < 1) {
        addIssue(result, ValidationCode::InvalidRasterChunk, path,
                 "chunked raster assets require document format 1.1 or newer");
        return;
    }
    // The canonical finite header does not serialize a chunk size. Its only
    // lossless representation is the model's default 256-pixel chunk size.
    if (document.canvasMode == CanvasMode::Finite && document.infiniteCanvas.chunkSize != 256) {
        addIssue(result, ValidationCode::InvalidRasterChunk, path,
                 "finite chunked raster assets require 256-pixel chunks");
        return;
    }

    std::unordered_set<std::uint64_t> coordinates;
    const std::int32_t chunkSize = document.infiniteCanvas.chunkSize;
    for (std::size_t chunkIndex = 0; chunkIndex < asset.chunks.size(); ++chunkIndex) {
        const RasterChunk &chunk = asset.chunks[chunkIndex];
        const std::string chunkPath = path + ".chunks[" + std::to_string(chunkIndex) + "]";
        const std::uint64_t key = (static_cast<std::uint64_t>(
                                       static_cast<std::uint32_t>(chunk.row)) << 32U)
            | static_cast<std::uint32_t>(chunk.column);
        const std::int64_t pixelX = static_cast<std::int64_t>(chunk.column) * chunkSize;
        const std::int64_t pixelY = static_cast<std::int64_t>(chunk.row) * chunkSize;
        const std::uint64_t expectedPixels = static_cast<std::uint64_t>(chunkSize)
            * static_cast<std::uint64_t>(chunkSize);
        if (!coordinates.insert(key).second
            || pixelX < std::numeric_limits<std::int32_t>::min()
            || pixelX > std::numeric_limits<std::int32_t>::max()
            || pixelY < std::numeric_limits<std::int32_t>::min()
            || pixelY > std::numeric_limits<std::int32_t>::max()
            || chunk.pixels.width != chunkSize
            || chunk.pixels.height != chunkSize
            || chunk.pixels.pixels.size() != expectedPixels) {
            addIssue(result, ValidationCode::InvalidRasterChunk, chunkPath,
                     "chunk coordinates must be unique and each chunk must match the canvas chunk size");
        }
        if (chunkIndex > 0) {
            const RasterChunk &prior = asset.chunks[chunkIndex - 1];
            if (chunk.row < prior.row
                || (chunk.row == prior.row && chunk.column <= prior.column)) {
                addIssue(result, ValidationCode::InvalidRasterChunk, chunkPath,
                         "raster chunks must use canonical row-major coordinate order");
            }
        }
    }
}

void validateVectorAsset(const VectorAsset &asset,
                         std::size_t index,
                         ValidationResult &result)
{
    const std::string assetPath = "assets[" + std::to_string(index) + "]";
    if (asset.viewport.width <= 0 || asset.viewport.height <= 0) {
        addIssue(result, ValidationCode::InvalidVectorAsset, assetPath + ".viewport",
                 "vector viewport must have a positive extent");
    }

    if (const auto error=validateShapeExpression(asset); !error.empty())
        addIssue(result,ValidationCode::InvalidVectorAsset,assetPath+".shape",error);

    for (std::size_t pathIndex = 0; pathIndex < asset.paths.size(); ++pathIndex) {
        const VectorPath &path = asset.paths[pathIndex];
        const std::string pathLocation = assetPath + ".paths["
            + std::to_string(pathIndex) + "]";
        if (path.commands.empty()
            || !std::holds_alternative<MoveTo>(path.commands.front())) {
            addIssue(result, ValidationCode::InvalidVectorAsset, pathLocation,
                     "a vector path must begin with MoveTo");
        }
        if (!path.fill && !path.stroke) {
            addIssue(result, ValidationCode::InvalidVectorAsset, pathLocation,
                     "a vector path must have a fill or stroke");
        }
        if (path.stroke
            && (!std::isfinite(path.stroke->width) || path.stroke->width <= 0.0)) {
            addIssue(result, ValidationCode::InvalidVectorAsset,
                     pathLocation + ".stroke.width",
                     "stroke width must be finite and positive");
        }
        for (std::size_t commandIndex = 0;
             commandIndex < path.commands.size();
             ++commandIndex) {
            if (!isFinite(path.commands[commandIndex])) {
                addIssue(result, ValidationCode::InvalidVectorAsset,
                         pathLocation + ".commands[" + std::to_string(commandIndex) + "]",
                         "vector coordinates must be finite");
            }
        }
    }
}

using AssetLookup = std::unordered_map<std::string, const Asset *>;

void validateAssetReference(const AssetLookup &assets,
                            const std::string &id,
                            const std::string &path,
                            ValidationResult &result,
                            const ContentKind *requiredKind = nullptr)
{
    const auto asset = assets.find(id);
    if (asset == assets.end()) {
        addIssue(result, ValidationCode::MissingAsset, path,
                 "source or keyframe references an unknown asset id");
        return;
    }
    if (requiredKind && contentKind(*asset->second) != *requiredKind) {
        addIssue(result, ValidationCode::ContentKindMismatch, path,
                 "the referenced asset kind must match the owning layer type");
    }
}

} // namespace

ValidationResult validate(const Document &document)
{
    ValidationResult result;

    if (document.formatVersion.minor < 28 &&
        (document.sequenceProject || !document.sequenceMedia.empty()))
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "sequenceProject",
                 "document-owned sequence projects require format 1.28");
    if(document.formatVersion.minor<29 && document.sequenceProject) {
        bool window=false;
        for(const auto &sequence:document.sequenceProject->sequences)
            for(const auto &track:sequence.tracks)
                std::visit([&](const auto &typed){
                    window|=typed.properties.effectTimeMap.has_value();
                    for(const auto &clip:typed.clips){
                        window|=clip.properties.contentWindow.has_value();
                        if constexpr(std::is_same_v<std::decay_t<decltype(clip)>,TimelineVideoClip>)
                            window|=clip.editableOriginal.has_value();
                    }
                },track);
        if(window)addIssue(result,ValidationCode::UnsupportedFormatVersion,"sequenceProject",
                           "clip windows and track-effect time maps require format 1.29");
    }
    if (!document.sequenceProject && !document.sequenceMedia.empty())
        addIssue(result, ValidationCode::InvalidSequenceProject, "sequenceMedia",
                 "owned sequence media require a sequence project");
    std::unordered_set<std::string> ownedSequenceIds;
    std::unordered_map<std::string, std::uint64_t> ownedSequenceSizes;
    std::unordered_map<std::string, std::string_view> ownedSequenceTypes;
    for (std::size_t i = 0; i < document.sequenceMedia.size(); ++i) {
        const auto &media = document.sequenceMedia[i];
        if (media.id.empty() || !ownedSequenceIds.insert(media.id).second ||
            !media.bytes || media.bytes->empty())
            addIssue(result, ValidationCode::InvalidSequenceProject,
                     "sequenceMedia[" + std::to_string(i) + "]",
                     "owned sequence media require a distinct ID and nonempty bytes");
        if (media.bytes) ownedSequenceSizes.emplace(media.id, std::uint64_t(media.bytes->size()));
        ownedSequenceTypes.emplace(media.id,media.mediaType);
    }
    if (document.sequenceProject) {
        const auto checked = validateTimelineProject(*document.sequenceProject);
        for (const auto &issue : checked.issues)
            addIssue(result, ValidationCode::InvalidSequenceProject,
                     "sequenceProject." + issue.path, issue.message);
        for (const auto &source : document.sequenceProject->mediaSources) {
            for (const auto &representation : source.representations) {
                if (!representation.uri.empty() ||
                    (representation.role != TimelineMediaRepresentationRole::OfflinePlaceholder &&
                     (representation.ownedMediaId.empty() || !ownedSequenceIds.contains(representation.ownedMediaId))) ||
                    (!representation.ownedMediaId.empty() && !ownedSequenceIds.contains(representation.ownedMediaId)))
                    addIssue(result, ValidationCode::InvalidSequenceProject,
                             "sequenceProject.mediaSources", "sequence media must resolve to document-owned bytes");
                const auto owned = ownedSequenceSizes.find(representation.ownedMediaId);
                if (representation.fileSizeBytes && owned != ownedSequenceSizes.end() &&
                    *representation.fileSizeBytes != owned->second)
                    addIssue(result, ValidationCode::InvalidSequenceProject,
                             "sequenceProject.mediaSources", "declared media size does not match owned bytes");
                for (const auto &attachment : representation.attachments)
                    if (!attachment.uri.empty() || attachment.data.empty())
                        addIssue(result, ValidationCode::InvalidSequenceProject,
                                 "sequenceProject.attachments", "sequence attachments must be owned bytes");
            }
        }
        for(const auto &sequence:document.sequenceProject->sequences)
            for(const auto &track:sequence.tracks)
                if(const auto *video=std::get_if<TimelineVideoTrack>(&track))
                    for(const auto &clip:video->clips)
                        if(clip.editableOriginal){
                            const auto owned=ownedSequenceTypes.find(clip.editableOriginal->ownedSnapshotId);
                            if(owned==ownedSequenceTypes.end() || owned->second!="application/vnd.iisacc.ii-shared-canvas")
                                addIssue(result,ValidationCode::InvalidSequenceProject,"sequenceProject.editableOriginal",
                                         "editable video sources require a document-owned IISC snapshot");
                        }
    }

    if (document.formatVersion.minor < 24 && !document.relations.empty())
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "relations", "selection and layer relations require format 1.24");
    if (document.formatVersion.minor < 32 && !document.relations.slices.empty())
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "relations.slices", "layer slices require format 1.32");
    if (document.formatVersion.minor < 35 && !document.relations.guides.empty())
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "relations.guides", "document guides require format 1.35");
    if (document.formatVersion.minor < 48 && !document.notes.empty())
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "notes", "document notes require format 1.48");
    std::unordered_set<std::string_view> noteIds;
    noteIds.reserve(document.notes.size());
    for (const auto &note : document.notes) {
        const auto validText=[](const std::string &value) {
            return value.find('\0')==std::string::npos && ii::core::valid_utf8(value);
        };
        if (note.id.empty() || !noteIds.insert(note.id).second || !validText(note.id) ||
            !validText(note.text) || !validText(note.author) || !std::isfinite(note.x) ||
            !std::isfinite(note.y) || (note.iconArgb && (*note.iconArgb>>24)!=255U))
            addIssue(result, ValidationCode::InvalidDocumentNote, "notes",
                     "note IDs, UTF-8 text, coordinates and optional opaque icon colors must be valid");
    }
    if (document.formatVersion.minor < 49 && !document.countGroups.empty())
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "countGroups", "document counts require format 1.49");
    std::unordered_set<std::string_view> countGroups, countMarkers;
    for (const auto &group : document.countGroups) {
        const auto validText=[](const std::string &value) {
            return !value.empty() && value.find('\0')==std::string::npos && ii::core::valid_utf8(value);
        };
        if (!validText(group.id) || !validText(group.name) || !countGroups.insert(group.id).second ||
            (group.colorArgb>>24)!=255U || group.markerSize<1 || group.markerSize>10 ||
            group.labelSize<8 || group.labelSize>72)
            addIssue(result,ValidationCode::InvalidDocumentCount,"countGroups","count group identity or presentation is invalid");
        for (const auto &marker:group.markers)
            if (!validText(marker.id) || !countMarkers.insert(marker.id).second ||
                !std::isfinite(marker.x) || !std::isfinite(marker.y))
                addIssue(result,ValidationCode::InvalidDocumentCount,"countGroups.markers","count marker identity or coordinates are invalid");
    }
    if (document.formatVersion.minor < 30 && std::ranges::any_of(document.relations.groups.groups(),
            [](const auto &group) { return group.mask.has_value() || !group.emptyAboveLayerId.empty(); }))
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "relations.groups", "group masks and empty-group anchors require format 1.30");
    if (document.formatVersion.minor < 41 && std::ranges::any_of(document.relations.groups.groups(),
            [](const auto &group) { return group.appearance!=LayerGroupAppearance{}; }))
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "relations.groups", "group appearance requires format 1.41");
    if (const auto error=document.relations.validate(document); !error.empty())
        addIssue(result, ValidationCode::InvalidSelectionLayerRelations, "relations", error);

    if (document.formatVersion.minor < 5 && !document.authorship.isEmpty()) {
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "authorship",
                 "authorship metadata requires format 1.5");
    }
    if (document.formatVersion.major != CurrentFormatMajor
        || document.formatVersion.minor > CurrentFormatMinor) {
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "formatVersion",
                 "the document version is not supported by this reader contract");
    }
    if (document.extent.width <= 0 || document.extent.height <= 0) {
        addIssue(result, ValidationCode::InvalidCanvasExtent, "extent",
                 "canvas extent must be positive");
    }
    if (!document.pixelAspectRatio.numerator || !document.pixelAspectRatio.denominator)
        addIssue(result,ValidationCode::InvalidPixelAspectRatio,"pixelAspectRatio","pixel aspect must be a positive rational");
    if (document.formatVersion.minor<27 && document.pixelAspectRatio!=DocumentPixelAspectRatio{})
        addIssue(result,ValidationCode::UnsupportedFormatVersion,"pixelAspectRatio","non-default pixel aspect requires format 1.27");
    if (document.colorEncoding) {
        const auto &value=*document.colorEncoding;
        bool validSpots=value.model==DocumentColorModel::Multichannel ?
            document.formatVersion.minor>=44 && !value.channels.empty() && value.channels.size()<=56 : value.channels.empty();
        for (const auto &ink:value.channels) {
            if (ink.name.empty() || ink.name.size()>1024 ||
                static_cast<unsigned>(ink.kind)>static_cast<unsigned>(DocumentChannelKind::Alpha)) validSpots=false;
            if (ink.kind==DocumentChannelKind::Alpha) {
                if (!ink.curve.empty() || ink.lab!=std::array<double,3>{}) validSpots=false;
                continue;
            }
            if (!std::isfinite(ink.lab[0]) || ink.lab[0]<0 || ink.lab[0]>100 ||
                !std::isfinite(ink.lab[1]) || ink.lab[1]<-128 || ink.lab[1]>127 ||
                !std::isfinite(ink.lab[2]) || ink.lab[2]<-128 || ink.lab[2]>127 ||
                ink.curve.size()<2 || ink.curve.size()>1024 ||
                (!ink.curve.empty() && (ink.curve.front().input!=0 || ink.curve.back().input!=1))) validSpots=false;
            double previous=-1;
            for (const auto &point:ink.curve) {
                if (!unitValue(point.input) || !unitValue(point.output) || point.input<=previous) validSpots=false;
                previous=point.input;
            }
        }
        if (document.formatVersion.minor<42 || static_cast<unsigned>(value.model)>static_cast<unsigned>(DocumentColorModel::Multichannel) ||
            (value.depth!=DocumentSampleDepth::U8 && value.depth!=DocumentSampleDepth::U16 && value.depth!=DocumentSampleDepth::F32) ||
            (value.depth==DocumentSampleDepth::F32 && value.model!=DocumentColorModel::Gray && value.model!=DocumentColorModel::Rgb) ||
            static_cast<unsigned>(value.intent)>static_cast<unsigned>(DocumentRenderingIntent::Absolute) ||
            !validSpots || !validProfileBytes(value.working) || !validProfileBytes(value.preview))
            addIssue(result,ValidationCode::InvalidColorEncoding,"colorEncoding","document color encoding or ICC profile is invalid");
    }
    if (document.pixelsPerInch && (!std::isfinite(*document.pixelsPerInch) || *document.pixelsPerInch<=0))
        addIssue(result,ValidationCode::InvalidPhysicalResolution,"pixelsPerInch","physical resolution must be finite and positive");
    if (document.pixelsPerInch && document.formatVersion.minor<33)
        addIssue(result,ValidationCode::UnsupportedFormatVersion,"pixelsPerInch","physical resolution requires format 1.33");
    if (document.measurementScale && !validMeasurementScale(*document.measurementScale))
        addIssue(result,ValidationCode::InvalidPhysicalResolution,"measurementScale","measurement calibration is invalid");
    if (document.measurementScale && document.formatVersion.minor<38)
        addIssue(result,ValidationCode::UnsupportedFormatVersion,"measurementScale","measurement calibration requires format 1.38");
    if (document.workPathAssetId && (document.workPathAssetId->empty() || !findVectorAsset(document,*document.workPathAssetId)))
        addIssue(result,ValidationCode::InvalidVectorAsset,"workPathAssetId","work path must reference a document-owned vector asset");
    if (document.workPathAssetId && document.formatVersion.minor<39)
        addIssue(result,ValidationCode::UnsupportedFormatVersion,"workPathAssetId","work paths require format 1.39");
    if (!document.workPathAssetId && document.workPathOrigin!=CanvasOrigin{})
        addIssue(result,ValidationCode::InvalidVectorAsset,"workPathOrigin","a missing work path cannot have an origin");
    const auto &workTransform=document.workPathTransform;
    const auto workDeterminant=workTransform.m11*workTransform.m22-workTransform.m12*workTransform.m21;
    if (!hasFiniteTransform(workTransform) || !std::isfinite(workDeterminant) || std::abs(workDeterminant)<=1e-12)
        addIssue(result,ValidationCode::InvalidVectorAsset,"workPathTransform","work path transform must be finite and invertible");
    if (!document.workPathAssetId && (workTransform.m11!=1 || workTransform.m12!=0 || workTransform.m21!=0 ||
        workTransform.m22!=1 || workTransform.translationX!=0 || workTransform.translationY!=0))
        addIssue(result,ValidationCode::InvalidVectorAsset,"workPathTransform","a missing work path cannot have a transform");
    const std::int64_t canvasRight = static_cast<std::int64_t>(canvasOrigin(document).x)
        + document.extent.width;
    const std::int64_t canvasBottom = static_cast<std::int64_t>(canvasOrigin(document).y)
        + document.extent.height;
    if (document.canvasMode == CanvasMode::Infinite) {
        if (document.formatVersion.minor < 1
            || !validChunkSize(document.infiniteCanvas.chunkSize)
            || canvasRight > std::numeric_limits<std::int32_t>::max()
            || canvasBottom > std::numeric_limits<std::int32_t>::max()) {
            addIssue(result, ValidationCode::InvalidInfiniteCanvas, "infiniteCanvas",
                     "infinite canvas geometry requires format 1.1, a power-of-two 32-4096 px chunk, and bounded coordinates");
        }
    } else if (document.infiniteCanvas.origin.x != 0
               || document.infiniteCanvas.origin.y != 0) {
        addIssue(result, ValidationCode::InvalidInfiniteCanvas, "infiniteCanvas.origin",
                 "a finite canvas must use the zero document origin");
    }
    if (document.timeline.frameRate.numerator == 0
        || document.timeline.frameRate.denominator == 0
        || document.timeline.frameCount == 0) {
        addIssue(result, ValidationCode::InvalidTimeline, "timeline",
                 "frame rate and frame count must be non-zero");
    }
    std::unordered_set<std::string> artboardIds;
    for (std::size_t index = 0; index < document.artboards.size(); ++index) {
        const auto &a = document.artboards[index];
        const auto path = "artboards[" + std::to_string(index) + "]";
        if (document.formatVersion.minor < 18)
            addIssue(result, ValidationCode::UnsupportedFormatVersion, path, "artboards require format 1.18");
        if (a.id.empty() || a.region.extent.width <= 0 || a.region.extent.height <= 0
            || std::int64_t(a.region.origin.x) + a.region.extent.width > std::numeric_limits<std::int32_t>::max()
            || std::int64_t(a.region.origin.y) + a.region.extent.height > std::numeric_limits<std::int32_t>::max())
            addIssue(result, ValidationCode::InvalidArtboard, path, "artboards require a stable id and positive bounded geometry");
        if (a.geometry) {
            if (document.formatVersion.minor < 27)
                addIssue(result, ValidationCode::UnsupportedFormatVersion, path, "oriented artboards require format 1.27");
            const auto &g=*a.geometry; const auto &t=g.transform;
            const double determinant=t.m11*t.m22-t.m12*t.m21;
            bool valid=g.extent.width>0 && g.extent.height>0 && std::isfinite(t.m11) &&
                std::isfinite(t.m12) && std::isfinite(t.m21) && std::isfinite(t.m22) &&
                std::isfinite(t.translationX) && std::isfinite(t.translationY) &&
                std::isfinite(determinant) && std::abs(determinant)>1e-12;
            for (const double x : {0.0,double(g.extent.width)}) for (const double y : {0.0,double(g.extent.height)}) {
                const double px=t.m11*x+t.m21*y+t.translationX, py=t.m12*x+t.m22*y+t.translationY;
                valid=valid && std::isfinite(px) && std::isfinite(py) &&
                    px>=a.region.origin.x && py>=a.region.origin.y &&
                    px<=double(a.region.origin.x)+a.region.extent.width &&
                    py<=double(a.region.origin.y)+a.region.extent.height;
            }
            if (!valid) addIssue(result, ValidationCode::InvalidArtboard, path,
                                 "oriented artboard requires an invertible transform inside its enclosing region");
        }
        if (!artboardIds.insert(a.id).second)
            addIssue(result, ValidationCode::DuplicateArtboardId, path + ".id", "artboard ids must be unique");
    }
    if (!document.artboards.empty() && documentViewRegion(document).extent.width <= 0)
        addIssue(result, ValidationCode::InvalidArtboard, "artboards", "combined canvas view exceeds signed 32-bit geometry");
    if (document.stableDiffusionMetadata) {
        if (document.formatVersion.minor < 2) {
            addIssue(result,
                     ValidationCode::InvalidStableDiffusionMetadata,
                     "stableDiffusionMetadata",
                     "Stable Diffusion metadata requires document format 1.2 or newer");
        }
        const StableDiffusionValidationResult metadataValidation =
            validateStableDiffusionMetadata(*document.stableDiffusionMetadata);
        for (const StableDiffusionValidationIssue &issue : metadataValidation.issues) {
            addIssue(result,
                     ValidationCode::InvalidStableDiffusionMetadata,
                     issue.path.empty()
                         ? "stableDiffusionMetadata"
                         : "stableDiffusionMetadata." + issue.path,
                     issue.message);
        }
    }

    if (document.publicationMetadata) {
        const auto &metadata = *document.publicationMetadata;
        const auto invalid = [&](const std::string &field, const char *message) {
            addIssue(result,ValidationCode::InvalidPublicationMetadata,"publicationMetadata."+field,message);
        };
        if (document.formatVersion.minor < 22)
            invalid("formatVersion","publication metadata requires format 1.22");
        std::unordered_set<std::string> ids;
        const auto known = [&](const std::string &id) {
            return id.empty() || artboardIds.contains(id);
        };
        for (const auto &canvas : metadata.canvases) {
            if (!known(canvas.artboardId) || !ids.insert(canvas.artboardId).second)
                invalid("canvases","publication canvases must reference distinct existing artboards or the root canvas");
        }
        if ((!metadata.coverArtboardId.empty() && !known(metadata.coverArtboardId))
            || (!metadata.coverArtboardId.empty() && !metadata.canvases.empty() && !ids.contains(metadata.coverArtboardId)))
            invalid("coverArtboardId","publication cover must reference an included artboard");
        for (const auto &[key,value] : metadata.settings)
            if (key.empty()) invalid("settings","publication setting names must not be empty");
    }

    AssetLookup assetsById;
    assetsById.reserve(document.assets.size());
    for (std::size_t index = 0; index < document.assets.size(); ++index) {
        const Asset &asset = document.assets[index];
        const std::string &id = assetId(asset);
        const std::string idPath = "assets[" + std::to_string(index) + "].id";
        if (id.empty()) {
            addIssue(result, ValidationCode::InvalidAssetId, idPath,
                     "asset id must not be empty");
        } else if (!assetsById.emplace(id, &asset).second) {
            addIssue(result, ValidationCode::DuplicateAssetId, idPath,
                     "asset ids must be unique");
        }

        if (const auto *fill = std::get_if<FillLayerContent>(&asset)) {
            std::string error;
            const auto finitePoint=[](Point p) { return std::isfinite(p.x) && std::isfinite(p.y) &&
                std::abs(p.x)<=1e9 && std::abs(p.y)<=1e9; };
            if (document.formatVersion.minor < 25) error="fill content requires format 1.25";
            else if (fill->extent.width<=0 || fill->extent.height<=0 ||
                     std::uint64_t(fill->extent.width)*fill->extent.height>67108864)
                error="fill extent exceeds the supported pixel budget";
            else if (static_cast<unsigned>(fill->kind)>static_cast<unsigned>(FillLayerKind::Pattern) ||
                     static_cast<unsigned>(fill->spread)>static_cast<unsigned>(FillGradientSpread::Repeat) ||
                     !finitePoint(fill->start) || !finitePoint(fill->end) || !finitePoint(fill->patternOrigin))
                error="fill parameters must be finite and supported";
            else if (!fill->patternAssetId.empty() && !findRasterAsset(document,fill->patternAssetId))
                error="fill pattern must reference a document-owned raster asset";
            else if (fill->kind==FillLayerKind::Pattern && fill->patternAssetId.empty())
                error="pattern fill requires a document-owned raster asset";
            else if (fill->stops.size()>256) error="fill has too many retained gradient stops";
            else {
                const double dx=fill->end.x-fill->start.x,dy=fill->end.y-fill->start.y;
                if ((fill->kind==FillLayerKind::LinearGradient || fill->kind==FillLayerKind::RadialGradient) &&
                    (fill->stops.size()<2 || dx*dx+dy*dy<=1e-18))
                    error="gradient needs distinct endpoints and 2 to 256 stops";
                double previous=-1;
                for (const auto &stop:fill->stops) {
                    if (!std::isfinite(stop.position) || stop.position<0 || stop.position>1 || stop.position<=previous)
                        error="gradient stops must be strictly increasing within [0,1]";
                    previous=stop.position;
                }
            }
            if (!error.empty()) addIssue(result,ValidationCode::InvalidLayerContent,"assets["+std::to_string(index)+"]",error);
        } else if (const auto *adjustment = std::get_if<AdjustmentLayerContent>(&asset)) {
            auto error=validateColorAdjustment(adjustment->adjustment);
            if (document.formatVersion.minor<25) error="adjustment content requires format 1.25";
            else if (adjustment->extent.width<=0 || adjustment->extent.height<=0 ||
                     std::uint64_t(adjustment->extent.width)*adjustment->extent.height>67108864)
                error="adjustment extent exceeds the supported pixel budget";
            if (!error.empty()) addIssue(result,ValidationCode::InvalidLayerContent,"assets["+std::to_string(index)+"]",error);
        } else if (const auto *raster = std::get_if<RasterAsset>(&asset)) {
            validateRasterAsset(*raster, index, result);
            if (auto error=nativeColorError(document,*raster); !error.empty())
                addIssue(result,ValidationCode::InvalidColorEncoding,"assets["+std::to_string(index)+"].nativeColor",std::move(error));
            if (auto error=nativeMaskError(document,*raster); !error.empty())
                addIssue(result,ValidationCode::InvalidColorEncoding,"assets["+std::to_string(index)+"].nativeMask",std::move(error));
            if (raster->scene3D && (document.formatVersion.minor<34 || raster->scene3D->empty()))
                addIssue(result,ValidationCode::InvalidScene3D,"assets["+std::to_string(index)+"].scene3D",
                         "3D source archives must be nonempty and require format 1.34");
            if (raster->textSource && (document.formatVersion.minor<50 || raster->scene3D || raster->nativeMask ||
                raster->textSource->text.empty() || raster->textSource->fontFamily.empty() ||
                raster->textSource->text.find('\0')!=std::string::npos || raster->textSource->fontFamily.find('\0')!=std::string::npos ||
                !ii::core::valid_utf8(raster->textSource->text) || !ii::core::valid_utf8(raster->textSource->fontFamily) ||
                !std::isfinite(raster->textSource->fontSize) || raster->textSource->fontSize<=0))
                addIssue(result,ValidationCode::InvalidLayerContent,"assets["+std::to_string(index)+"].textSource",
                         "text sources require format 1.50, valid text, font, size and a compatible raster");
        } else if (const auto *vector = std::get_if<VectorAsset>(&asset)) {
            validateVectorAsset(*vector, index, result);
            if (vector->shape && document.formatVersion.minor < 26)
                addIssue(result,ValidationCode::InvalidVectorAsset,"assets["+std::to_string(index)+"].shape",
                         "compound vector shapes require format 1.26");
        } else if (const auto *mlsd = std::get_if<MlsdAsset>(&asset)) {
            const auto message = validateMlsdAsset(*mlsd);
            if (document.formatVersion.minor < 12 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidMlsd, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 12 ? "MLSD assets require format 1.12" : message);
            }
        } else if (const auto *canny = std::get_if<CannyAsset>(&asset)) {
            const auto message = validateCannyAsset(*canny);
            if (document.formatVersion.minor < 11 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidCanny, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 11 ? "binary line assets require format 1.11" : message);
            }
        } else if (const auto *scribble = std::get_if<ScribbleAsset>(&asset)) {
            const auto message = validateScribbleAsset(*scribble);
            if (document.formatVersion.minor < 11 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidScribble, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 11 ? "binary line assets require format 1.11" : message);
            }
        } else if (const auto *lineArt = std::get_if<LineArtAsset>(&asset)) {
            const auto message = validateLineArtAsset(*lineArt);
            if (document.formatVersion.minor < 10 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidLineArt, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 10 ? "line art assets require format 1.10" : message);
            }
        } else if (const auto *normalMap = std::get_if<NormalMapAsset>(&asset)) {
            const auto message = validateNormalMapAsset(*normalMap);
            if (document.formatVersion.minor < 13 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidNormalMap, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 13 ? "normalMap assets require format 1.13" : message);
            }
        } else if (const auto *shuffle = std::get_if<ShuffleAsset>(&asset)) {
            const auto message = validateShuffleAsset(*shuffle);
            if (document.formatVersion.minor < 14 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidShuffle, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 14 ? "shuffle assets require format 1.14" : message);
            }
        } else if (const auto *tile = std::get_if<TileAsset>(&asset)) {
            const auto message = validateTileAsset(*tile);
            if (document.formatVersion.minor < 15 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidTile, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 15 ? "tile assets require format 1.15" : message);
            }
        } else if (const auto *reference = std::get_if<ReferenceAsset>(&asset)) {
            const auto message = validateReferenceAsset(*reference);
            if (document.formatVersion.minor < 16 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidReference, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 16 ? "reference assets require format 1.16" : message);
            }
        } else if (const auto *ipAdapter = std::get_if<IpAdapterAsset>(&asset)) {
            const auto message = validateIpAdapterAsset(*ipAdapter);
            if (document.formatVersion.minor < 17 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidIpAdapter, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 17 ? "ipAdapter assets require format 1.17" : message);
            }
        } else if (const auto *linked = std::get_if<LinkedCanvasAsset>(&asset)) {
            // Recursive container integrity and limits are checked by the codec
            // and resolver. This check only establishes the model shape.
            if (document.formatVersion.minor < 23 || linked->document.empty())
                addIssue(result, ValidationCode::InvalidLinkedCanvas, "assets[" + std::to_string(index) + "]",
                         "linked canvases require format 1.23 and an owned document");
        } else if (const auto *depth = std::get_if<DepthAsset>(&asset)) {
            const auto message = validateDepthAsset(*depth);
            if (document.formatVersion.minor < 9 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidDepth, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 9 ? "depth assets require format 1.9" : message);
            }
        } else if (const auto *pose = std::get_if<PoseAsset>(&asset)) {
            const auto message = validatePoseAsset(*pose);
            if (document.formatVersion.minor < 8 || !message.empty()) {
                addIssue(result, ValidationCode::InvalidPose, "assets[" + std::to_string(index) + "]",
                    document.formatVersion.minor < 8 ? "pose assets require format 1.8" : message);
            }
        } else if (const auto *video = std::get_if<VideoAsset>(&asset)) {
            validateVideoAsset(document, *video, index, result);
        } else {
            validateChunkedRasterAsset(document,
                                       std::get<ChunkedRasterAsset>(asset),
                                       index,
                                       result);
        }
    }

    std::unordered_map<std::string, const AudioAsset *> audioAssetsById;
    if ((!document.audioAssets.empty() || !document.audioTracks.empty())
        && document.formatVersion.minor < 4) {
        addIssue(result, ValidationCode::UnsupportedFormatVersion, "audioTracks",
                 "audio assets and tracks require document format 1.4 or newer");
    }
    for (std::size_t index = 0; index < document.audioAssets.size(); ++index) {
        const AudioAsset &asset = document.audioAssets[index];
        const std::string path = "audioAssets[" + std::to_string(index) + "]";
        if (asset.id.empty()) {
            addIssue(result, ValidationCode::InvalidAssetId, path + ".id",
                     "audio asset id must not be empty");
        } else if (assetsById.contains(asset.id)
                   || !audioAssetsById.emplace(asset.id, &asset).second) {
            addIssue(result, ValidationCode::DuplicateAssetId, path + ".id",
                     "visual and audio asset ids must be unique");
        }
        if (asset.sampleRate < 8000 || asset.sampleRate > 192000
            || asset.channelCount < 1 || asset.channelCount > 2
            || asset.samples.empty()
            || (asset.channelCount != 0 && asset.samples.size() % asset.channelCount != 0)) {
            addIssue(result, ValidationCode::InvalidAudioAsset, path,
                     "audio requires non-empty interleaved PCM16, 1-2 channels, and 8000-192000 Hz");
        }
    }

    std::unordered_set<std::string> layerIds;
    std::unordered_map<std::string, const Layer *> layersById;
    std::unordered_map<std::string, std::size_t> layerPositions;
    std::unordered_map<std::string, const KeyframedSource *> keyframedSources;
    layersById.reserve(document.layers.size());
    layerPositions.reserve(document.layers.size());
    keyframedSources.reserve(document.layers.size());
    for (std::size_t index = 0; index < document.layers.size(); ++index) {
        const Layer &layer = document.layers[index];
        const LayerProperties &properties = layerProperties(layer);
        const ContentKind requiredKind = contentKind(layer);
        const std::string layerPath = "layers[" + std::to_string(index) + "]";
        if (const auto error = validateAppearance(document, layer, index); !error.empty())
            addIssue(result, ValidationCode::InvalidLayer, layerPath + ".appearance", error);
        if (document.formatVersion.minor < 20
            && (properties.appearance != LayerAppearance{} || static_cast<unsigned>(properties.blendMode) > 4))
            addIssue(result, ValidationCode::UnsupportedFormatVersion, layerPath,
                "extended blend modes and layer appearance require format 1.20");
        if (document.formatVersion.minor < 21
            && (!properties.appearance.maskStack.empty() || !properties.appearance.maskStackEnabled))
            addIssue(result, ValidationCode::UnsupportedFormatVersion, layerPath,
                "mask stacks require format 1.21");
        if (properties.artboardId) {
            if (document.formatVersion.minor < 18)
                addIssue(result, ValidationCode::UnsupportedFormatVersion, layerPath + ".artboardId", "artboard membership requires format 1.18");
            if (!artboardIds.contains(*properties.artboardId))
                addIssue(result, ValidationCode::MissingArtboard, layerPath + ".artboardId", "layer must reference an existing artboard");
        }
        bool hasUniqueLayerId = false;
        if (properties.id.empty()) {
            addIssue(result, ValidationCode::InvalidLayer, layerPath + ".id",
                     "layer id must not be empty");
        } else if (!layerIds.insert(properties.id).second) {
            addIssue(result, ValidationCode::DuplicateLayerId, layerPath + ".id",
                     "layer ids must be unique");
        } else {
            hasUniqueLayerId = true;
            layersById.emplace(properties.id, &layer);
            layerPositions.emplace(properties.id, index);
        }
        if (!std::isfinite(properties.opacity)
            || properties.opacity < 0.0
            || properties.opacity > 1.0
            || !hasFiniteTransform(properties.transform)
            || !isSupportedLayerBlendMode(properties.blendMode)) {
            addIssue(result, ValidationCode::InvalidLayer, layerPath,
                     "layer opacity, transform, and blend mode must be supported and in range");
        }
        if (properties.frameRange
            && (document.formatVersion.minor < 3
                || properties.frameRange->firstFrame
                    > properties.frameRange->lastFrame
                || properties.frameRange->lastFrame
                    >= document.timeline.frameCount)) {
            addIssue(result,
                     ValidationCode::InvalidLayerFrameRange,
                     layerPath + ".properties.frameRange",
                     "an explicit inclusive layer frame range requires format 1.3 and must remain ordered inside the timeline");
        }

        if (const auto *mlsd = std::get_if<MlsdLayer>(&layer)) {
            const auto &c = mlsd->control;
            if (document.formatVersion.minor < 12 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidMlsd, layerPath, "mlsd layers require format 1.12 and valid control settings");
            }
        }
        if (const auto *canny = std::get_if<CannyLayer>(&layer)) {
            const auto &c = canny->control;
            if (document.formatVersion.minor < 11 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidCanny, layerPath, "canny layers require format 1.11 and valid control settings");
            }
        }
        if (const auto *scribble = std::get_if<ScribbleLayer>(&layer)) {
            const auto &c = scribble->control;
            if (document.formatVersion.minor < 11 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidScribble, layerPath, "scribble layers require format 1.11 and valid control settings");
            }
        }
        if (const auto *lineArt = std::get_if<LineArtLayer>(&layer)) {
            const auto &c = lineArt->control;
            if (document.formatVersion.minor < 10 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidLineArt, layerPath, "lineArt layers require format 1.10 and valid control settings");
            }
        }
        if (const auto *normalMap = std::get_if<NormalMapLayer>(&layer)) {
            const auto &c = normalMap->control;
            if (document.formatVersion.minor < 13 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidNormalMap, layerPath, "normalMap layers require format 1.13 and valid control settings");
            }
        }
        if (const auto *shuffle = std::get_if<ShuffleLayer>(&layer)) {
            const auto &c = shuffle->control;
            if (document.formatVersion.minor < 14 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidShuffle, layerPath, "shuffle layers require format 1.14 and valid control settings");
            }
        }
        if (const auto *tile = std::get_if<TileLayer>(&layer)) {
            const auto &c = tile->control;
            if (document.formatVersion.minor < 15 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidTile, layerPath, "tile layers require format 1.15 and valid control settings");
            }
        }
        if (const auto *reference = std::get_if<ReferenceLayer>(&layer)) {
            const auto referenceError=validateReferenceSettings(reference->reference);
            if (!referenceError.empty()) addIssue(result,ValidationCode::InvalidReference,layerPath+".reference",referenceError);
            const auto &c = reference->control;
            if (document.formatVersion.minor < 16 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidReference, layerPath, "reference layers require format 1.16 and valid control settings");
            }
        }
        if (const auto *ipAdapter = std::get_if<IpAdapterLayer>(&layer)) {
            const auto sourceError=validateIpAdapterLayerSources(document,*ipAdapter);
            if (!sourceError.empty()) addIssue(result,ValidationCode::InvalidIpAdapter,layerPath+".source",sourceError);
            const auto &c = ipAdapter->control;
            if (document.formatVersion.minor < 17 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidIpAdapter, layerPath, "ipAdapter layers require format 1.17 and valid control settings");
            }
        }
        if (const auto *depth = std::get_if<DepthLayer>(&layer)) {
            const auto &c = depth->control;
            if (document.formatVersion.minor < 9 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidDepth, layerPath, "depth layers require format 1.9 and valid control settings");
            }
        }
        if (const auto *pose = std::get_if<PoseLayer>(&layer)) {
            const auto &c = pose->control;
            if (document.formatVersion.minor < 8 || !std::isfinite(c.conditioningScale) || c.conditioningScale < 0
                || !std::isfinite(c.guidanceStart) || !std::isfinite(c.guidanceEnd)
                || c.guidanceStart < 0 || c.guidanceEnd > 1 || c.guidanceStart >= c.guidanceEnd) {
                addIssue(result, ValidationCode::InvalidPose, layerPath, "pose layers require format 1.8 and valid control settings");
            }
        }
        if (const auto *semantic = std::get_if<SemanticSegmentLayer>(&layer)) {
            for (const auto &issue : validateSemanticSegment(document, *semantic)) {
                addIssue(result, ValidationCode::InvalidSemanticSegment, layerPath + "." + issue.path, issue.message);
            }
        }
        validateMotion(document, properties, layerPath + ".properties", result);
        if (const auto *dynamic=std::get_if<DynamicBitmapLayer>(&layer);dynamic && !dynamic->originalFrames.empty()) {
            const auto range=properties.frameRange;
            const auto count=range && range->firstFrame<=range->lastFrame
                ? std::uint64_t(range->lastFrame)-range->firstFrame+1 : 0;
            bool valid=document.formatVersion.minor>=37 && count && range->lastFrame<document.timeline.frameCount &&
                dynamic->originalFrames.front().offset==0;
            std::optional<FrameIndex> prior;
            for (const auto &entry:dynamic->originalFrames) {
                const auto *asset=findAsset(document,entry.assetId);
                const auto *raster=asset ? std::get_if<RasterAsset>(asset) : nullptr;
                // Original entries beyond a trimmed exposure remain owned so
                // extending the range can reveal the same footage again.
                if ((prior && entry.offset<=*prior) || !asset ||
                    (!raster && !std::holds_alternative<ChunkedRasterAsset>(*asset)) || (raster && raster->scene3D)) valid=false;
                prior=entry.offset;
            }
            if (!valid) addIssue(result,ValidationCode::InvalidVideoPlayback,layerPath+".originalFrames",
                "original dynamic video frames require format 1.37 and ordered, owned bitmap assets");
        }
        if (const auto *dynamic=std::get_if<DynamicBitmapLayer>(&layer);dynamic && dynamic->sourceFootage) {
            const auto &footage=*dynamic->sourceFootage;
            bool valid=document.formatVersion.minor>=40 && !dynamic->originalFrames.empty() &&
                footage.frameRate.numerator && footage.frameRate.denominator && !footage.frames.empty();
            std::optional<CanvasExtent> extent;
            for (const auto &id:footage.frames) {
                const auto *raster=findRasterAsset(document,id);
                if (!raster || raster->scene3D) {valid=false;continue;}
                const CanvasExtent current{raster->pixels.width,raster->pixels.height};
                if (extent && *extent!=current) valid=false;else extent=current;
            }
            if (!valid) addIssue(result,ValidationCode::InvalidVideoPlayback,layerPath+".sourceFootage",
                "original footage requires format 1.40, a frame rate and matching owned raster frames");
        }
        if (const auto *video = std::get_if<VideoLayer>(&layer)) {
            const auto *source = staticLayerSource(layer);
            const auto *asset = source ? findVideoAsset(document, source->assetId) : nullptr;
            const auto &playback = video->playback;
            if (document.formatVersion.minor < 6 || !source
                || (playback.endBehavior != VideoEndBehavior::Transparent && playback.endBehavior != VideoEndBehavior::Hold)
                || (asset && (playback.sourceInFrame >= playback.sourceOutFrame.value_or(asset->frames.size())
                    || playback.sourceOutFrame.value_or(asset->frames.size()) > asset->frames.size()))) {
                addIssue(result, ValidationCode::InvalidVideoPlayback, layerPath + ".playback",
                         "video requires format 1.6, one static video source, a nonempty source trim and supported end behavior");
            }
            if (!playback.frameMap.empty()) {
                const auto range=properties.frameRange.value_or(LayerFrameRange{0,document.timeline.frameCount ? document.timeline.frameCount-1 : 0});
                const auto count=std::uint64_t(range.lastFrame)-range.firstFrame+1;
                const bool invalidRange=range.firstFrame>range.lastFrame || range.lastFrame>=document.timeline.frameCount;
                const std::uint64_t end=asset ? (playback.sourceOutFrame ? *playback.sourceOutFrame : asset->frames.size()) : 0;
                const bool invalidEntry=asset && std::ranges::any_of(playback.frameMap,[&](const auto &entry) {
                    return entry && (*entry<playback.sourceInFrame || *entry>=end);
                });
                if (document.formatVersion.minor<31 || invalidRange || count!=playback.frameMap.size() || invalidEntry)
                    addIssue(result,ValidationCode::InvalidVideoPlayback,layerPath+".playback.frameMap",
                             "explicit video frames require format 1.31, the complete exposure and valid source indices");
            }
            if (!playback.editedFrames.empty()) {
                const auto range=properties.frameRange.value_or(LayerFrameRange{0,document.timeline.frameCount ? document.timeline.frameCount-1 : 0});
                const auto count=range.firstFrame<=range.lastFrame ? std::uint64_t(range.lastFrame)-range.firstFrame+1 : 0;
                bool valid=document.formatVersion.minor>=36 && count && range.lastFrame<document.timeline.frameCount && asset && !asset->frames.empty();
                std::optional<FrameIndex> prior;
                for (const auto &entry:playback.editedFrames) {
                    const auto *edited=findRasterAsset(document,entry.assetId);
                    if ((prior && entry.offset<=*prior) || entry.offset>=count || !edited || edited->scene3D ||
                        (asset && !asset->frames.empty() && edited &&
                         (edited->pixels.width!=asset->frames.front().width || edited->pixels.height!=asset->frames.front().height)))
                        valid=false;
                    prior=entry.offset;
                }
                if (!valid) addIssue(result,ValidationCode::InvalidVideoPlayback,layerPath+".playback.editedFrames",
                    "edited video frames require format 1.36, distinct exposure offsets and equal-sized raster assets");
            }
        }

        if (const auto *source = staticLayerSource(layer)) {
            validateAssetReference(assetsById, source->assetId,
                                   layerPath + ".source.assetId", result, &requiredKind);
            continue;
        }

        const auto &source = *keyframedLayerSource(layer);
        if (hasUniqueLayerId) {
            keyframedSources.emplace(properties.id, keyframedLayerSource(layer));
        }
        if (source.frameIndices.empty()) {
            addIssue(result, ValidationCode::InvalidKeyframes,
                     layerPath + ".source.frameIndices",
                     "a keyframed layer must index at least its frame-zero owner");
        }
        for (std::size_t framePosition = 0;
             framePosition < source.frameIndices.size();
             ++framePosition) {
            const FrameIndex frame = source.frameIndices[framePosition];
            const std::string indexPath = layerPath + ".source.frameIndices["
                + std::to_string(framePosition) + "]";
            if (frame >= document.timeline.frameCount) {
                addIssue(result, ValidationCode::InvalidKeyframes, indexPath,
                         "a derived owner-frame index must remain inside the timeline");
            }
            if ((framePosition == 0 && frame != 0)
                || (framePosition > 0
                    && frame <= source.frameIndices[framePosition - 1])) {
                addIssue(result, ValidationCode::InvalidKeyframes, indexPath,
                         "derived owner-frame indices must start at zero and be strictly increasing");
            }
        }
    }

    std::unordered_set<std::string> audioClipIds;
    for (std::size_t trackIndex = 0; trackIndex < document.audioTracks.size(); ++trackIndex) {
        const AudioTrackLayer &track = document.audioTracks[trackIndex];
        const std::string trackPath = "audioTracks[" + std::to_string(trackIndex) + "]";
        if (track.id.empty()) {
            addIssue(result, ValidationCode::InvalidAudioTrack, trackPath + ".id",
                     "audio track id must not be empty");
        } else if (!layerIds.insert(track.id).second) {
            addIssue(result, ValidationCode::DuplicateLayerId, trackPath + ".id",
                     "visual and audio track ids must be unique");
        }
        if (!std::isfinite(track.gainDb) || track.gainDb < -96.0 || track.gainDb > 24.0) {
            addIssue(result, ValidationCode::InvalidAudioTrack, trackPath + ".gainDb",
                     "audio track gain must be finite and within -96 to 24 dB");
        }
        std::uint64_t previousEnd = 0;
        for (std::size_t clipIndex = 0; clipIndex < track.clips.size(); ++clipIndex) {
            const AudioClip &clip = track.clips[clipIndex];
            const std::string clipPath = trackPath + ".clips[" + std::to_string(clipIndex) + "]";
            if (clip.id.empty()) {
                addIssue(result, ValidationCode::InvalidAudioClip, clipPath + ".id",
                         "audio clip id must not be empty");
            } else if (!audioClipIds.insert(clip.id).second) {
                addIssue(result, ValidationCode::DuplicateAudioClipId, clipPath + ".id",
                         "audio clip ids must be unique across all tracks");
            }
            const std::uint64_t end = static_cast<std::uint64_t>(clip.startFrame) + clip.durationFrames;
            if (clip.durationFrames == 0 || end > document.timeline.frameCount
                || (clipIndex > 0 && clip.startFrame < previousEnd)) {
                addIssue(result, ValidationCode::InvalidAudioClip, clipPath,
                         "audio clips require positive duration, timeline bounds, and nonoverlapping start order");
            }
            previousEnd = end;
            if (!std::isfinite(clip.gainDb) || clip.gainDb < -96.0 || clip.gainDb > 24.0) {
                addIssue(result, ValidationCode::InvalidAudioClip, clipPath + ".gainDb",
                         "audio clip gain must be finite and within -96 to 24 dB");
            }
            const auto found = audioAssetsById.find(clip.assetId);
            if (found == audioAssetsById.end()) {
                addIssue(result, ValidationCode::MissingAsset, clipPath + ".assetId",
                         "an audio clip must reference an existing audio asset");
                continue;
            }
            const AudioAsset &asset = *found->second;
            const std::optional<std::uint64_t> required = audioSampleFrameCount(
                clip.durationFrames, document.timeline.frameRate, asset.sampleRate);
            const std::uint64_t available = asset.channelCount == 0
                ? 0 : asset.samples.size() / asset.channelCount;
            if (!required || clip.sourceOffsetSamples > available
                || *required > available - clip.sourceOffsetSamples) {
                addIssue(result, ValidationCode::InvalidAudioClip, clipPath + ".sourceOffsetSamples",
                         "audio clip trim plus its exact rational duration must fit the source sample frames");
            }
        }
    }

    std::unordered_map<std::string, std::vector<FrameIndex>> observedFrameIndices;
    observedFrameIndices.reserve(keyframedSources.size());
    for (std::size_t framePosition = 0;
         framePosition < document.frames.size();
         ++framePosition) {
        const Frame &frame = document.frames[framePosition];
        const std::string framePath = "frames[" + std::to_string(framePosition) + "]";
        if (frame.index >= document.timeline.frameCount) {
            addIssue(result, ValidationCode::InvalidKeyframes,
                     framePath + ".index",
                     "frame-owned keyframes must remain inside the document timeline");
        }
        if (framePosition > 0
            && frame.index <= document.frames[framePosition - 1].index) {
            addIssue(result, ValidationCode::InvalidKeyframes,
                     framePath + ".index",
                     "frames that own keyframes must be strictly increasing");
        }
        if (frame.keyframes.empty()) {
            addIssue(result, ValidationCode::InvalidKeyframes,
                     framePath + ".keyframes",
                     "a persisted frame must directly own at least one keyframe");
            continue;
        }

        for (std::size_t keyframePosition = 0;
             keyframePosition < frame.keyframes.size();
             ++keyframePosition) {
            const Keyframe &keyframe = frame.keyframes[keyframePosition];
            const std::string keyframePath = framePath + ".keyframes["
                + std::to_string(keyframePosition) + "]";
            if (keyframe.layerId.empty()) {
                addIssue(result, ValidationCode::InvalidKeyframes,
                         keyframePath + ".layerId",
                         "a frame-owned keyframe must have a non-empty layer id");
                continue;
            }
            if (keyframePosition > 0
                && keyframe.layerId
                    <= frame.keyframes[keyframePosition - 1].layerId) {
                addIssue(result, ValidationCode::InvalidKeyframes,
                         keyframePath + ".layerId",
                         "frame-owned keyframes must use unique canonical layer-id order");
            }

            const auto owner = layersById.find(keyframe.layerId);
            if (owner == layersById.end()) {
                addIssue(result, ValidationCode::InvalidKeyframes,
                         keyframePath + ".layerId",
                         "a frame-owned keyframe must reference an existing layer");
                continue;
            }
            if (!(keyframedLayerSource(*owner->second) != nullptr)) {
                addIssue(result, ValidationCode::InvalidKeyframes,
                         keyframePath + ".layerId",
                         "a frame-owned keyframe may reference only a keyframed layer");
                continue;
            }

            observedFrameIndices[keyframe.layerId].push_back(frame.index);
            const ContentKind requiredKind = contentKind(*owner->second);
            validateAssetReference(assetsById, keyframe.assetId,
                                   keyframePath + ".assetId", result, &requiredKind);
        }
    }

    for (const auto &[layerId, source] : keyframedSources) {
        const auto observed = observedFrameIndices.find(layerId);
        const std::vector<FrameIndex> empty;
        const std::vector<FrameIndex> &owners = observed == observedFrameIndices.end()
            ? empty
            : observed->second;
        if (source->frameIndices != owners) {
            const auto position = layerPositions.find(layerId);
            addIssue(result, ValidationCode::InvalidKeyframes,
                     position != layerPositions.end()
                         ? "layers[" + std::to_string(position->second)
                             + "].source.frameIndices"
                         : "layers",
                     "the derived frame index must exactly match every frame that owns this layer's keyframe");
        }
    }

    return result;
}

} // namespace iiSharedCanvas
