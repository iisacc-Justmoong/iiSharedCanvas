#include "Serialization/IiscCodec.h"
#include "Serialization/DocumentRecords_p.hpp"
#include "Bitmap/RasterProcessingFields_p.hpp"
#include "Bitmap/TiledMask.h"
#include "Vector/VectorEquality_p.hpp"
#include "Timeline/TimelineProjectCodec_p.hpp"

#include "Validation/Validation.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

namespace iiSharedCanvas {

namespace {

constexpr std::array<std::uint8_t, 8> ContainerMagic{
    'I', 'I', 'S', 'C', '\r', '\n', 0x1aU, '\n',
};
constexpr std::uint32_t ContainerFlags = 0;
constexpr std::uint32_t ContainerReserved = 0;

enum class RasterEncoding : std::uint8_t {
    RawArgb32 = 0,
    RunLengthArgb32 = 1,
};

struct DecodeFailure final : std::runtime_error {
    DecodeFailure(IiscErrorCode failureCode,
                  std::uint64_t failureOffset,
                  std::string failureMessage)
        : std::runtime_error(failureMessage),
          code(failureCode),
          offset(failureOffset)
    {
    }

    IiscErrorCode code;
    std::uint64_t offset;
};

class ByteWriter final {
public:
    void writeU8(std::uint8_t value)
    {
        m_bytes.push_back(value);
    }

    void writeU16(std::uint16_t value)
    {
        writeUnsigned(value);
    }

    void writeU32(std::uint32_t value)
    {
        writeUnsigned(value);
    }

    void writeU64(std::uint64_t value)
    {
        writeUnsigned(value);
    }

    void writeI32(std::int32_t value)
    {
        writeU32(std::bit_cast<std::uint32_t>(value));
    }

    void writeDouble(double value)
    {
        static_assert(sizeof(double) == sizeof(std::uint64_t));
        static_assert(std::numeric_limits<double>::is_iec559);
        writeU64(std::bit_cast<std::uint64_t>(value));
    }

    void writeBytes(std::span<const std::uint8_t> values)
    {
        m_bytes.insert(m_bytes.end(), values.begin(), values.end());
    }

    void writeString(const std::string &value)
    {
        writeU32(static_cast<std::uint32_t>(value.size()));
        writeBytes(std::span<const std::uint8_t>(
            reinterpret_cast<const std::uint8_t *>(value.data()), value.size()));
    }

    [[nodiscard]] const std::vector<std::uint8_t> &bytes() const noexcept
    {
        return m_bytes;
    }

    [[nodiscard]] std::vector<std::uint8_t> takeBytes() noexcept
    {
        return std::exchange(m_bytes, {});
    }

private:
    template <typename Unsigned>
    void writeUnsigned(Unsigned value)
    {
        static_assert(std::is_unsigned_v<Unsigned>);
        for (std::size_t index = 0; index < sizeof(Unsigned); ++index) {
            m_bytes.push_back(static_cast<std::uint8_t>(value & 0xffU));
            value >>= 8U;
        }
    }

    std::vector<std::uint8_t> m_bytes;
};

class ByteReader final {
public:
    explicit ByteReader(std::span<const std::uint8_t> bytes,
                        std::uint64_t baseOffset = 0) noexcept
        : m_bytes(bytes),
          m_baseOffset(baseOffset)
    {
    }

    [[nodiscard]] std::uint64_t offset() const noexcept
    {
        return m_baseOffset + m_position;
    }

    [[nodiscard]] std::uint64_t remaining() const noexcept
    {
        return m_bytes.size() - m_position;
    }

    [[nodiscard]] bool empty() const noexcept
    {
        return m_position == m_bytes.size();
    }

    std::uint8_t readU8()
    {
        require(1);
        return m_bytes[m_position++];
    }

    std::uint16_t readU16()
    {
        return readUnsigned<std::uint16_t>();
    }

    std::uint32_t readU32()
    {
        return readUnsigned<std::uint32_t>();
    }

    std::uint64_t readU64()
    {
        return readUnsigned<std::uint64_t>();
    }

    std::int32_t readI32()
    {
        return std::bit_cast<std::int32_t>(readU32());
    }

    double readDouble()
    {
        return std::bit_cast<double>(readU64());
    }

    std::span<const std::uint8_t> readBytes(std::uint64_t count)
    {
        if (count > std::numeric_limits<std::size_t>::max()) {
            fail(IiscErrorCode::LimitExceeded, "byte range exceeds the platform address space");
        }
        require(static_cast<std::size_t>(count));
        const auto result = m_bytes.subspan(m_position, static_cast<std::size_t>(count));
        m_position += static_cast<std::size_t>(count);
        return result;
    }

    [[noreturn]] void fail(IiscErrorCode code, std::string message) const
    {
        throw DecodeFailure(code, offset(), std::move(message));
    }

private:
    template <typename Unsigned>
    Unsigned readUnsigned()
    {
        static_assert(std::is_unsigned_v<Unsigned>);
        require(sizeof(Unsigned));
        Unsigned value = 0;
        for (std::size_t index = 0; index < sizeof(Unsigned); ++index) {
            value |= static_cast<Unsigned>(m_bytes[m_position++]) << (index * 8U);
        }
        return value;
    }

    void require(std::size_t count) const
    {
        if (count > m_bytes.size() - m_position) {
            fail(IiscErrorCode::TruncatedData, "container ended before the declared value");
        }
    }

    std::span<const std::uint8_t> m_bytes;
    std::size_t m_position = 0;
    std::uint64_t m_baseOffset = 0;
};

struct LimitTotals {
    std::uint64_t scene3DBytes = 0;
    std::uint64_t selectionTiles = 0;
    std::uint64_t selectionDenseBytes = 0;
    std::uint64_t embeddedCanvasBytes = 0;
    std::uint64_t rasterPixels = 0;
    std::uint64_t depthSamples = 0;
    std::uint64_t ipAdapterValues = 0;
    std::uint64_t referenceSamples = 0;
    std::uint64_t tileSamples = 0;
    std::uint64_t shuffleSamples = 0;
    std::uint64_t normalMapSamples = 0;
    std::uint64_t lineArtSamples = 0;
    std::uint64_t cannySamples = 0, scribbleSamples = 0;
    std::uint64_t mlsdSegments = 0;
    std::uint64_t rasterChunks = 0;
    std::uint64_t vectorPaths = 0;
    std::uint64_t shapeNodes = 0;
    std::uint64_t pathCommands = 0;
    std::uint64_t keyframes = 0;
    std::uint64_t stringBytes = 0;
    std::uint64_t metadataEntries = 0;
    std::uint64_t audioSamples = 0;
    std::uint64_t audioClips = 0;
    std::uint64_t videoFrames = 0;
    std::uint64_t videoFrameMappings = 0;
    std::uint64_t motionKeyframes = 0;
    std::uint64_t layerFilters = 0;
    std::uint64_t fillGradientStops = 0;
    std::uint64_t layerStyles = 0;
    std::uint64_t nativeColorBytes = 0, colorProfileBytes = 0;
    std::uint64_t maskStackEntries = 0;
    std::uint64_t posePeople = 0, poseExpressions = 0, poseDeltas = 0;
    std::uint64_t semanticClasses = 0, semanticRegions = 0, semanticEntries = 0;
};

IiscError makeError(IiscErrorCode code, std::uint64_t offset, std::string message)
{
    return {code, offset, std::move(message)};
}

bool addWithin(std::uint64_t &total, std::uint64_t amount, std::uint64_t maximum) noexcept
{
    if (amount > maximum || total > maximum - amount) {
        return false;
    }
    total += amount;
    return true;
}

bool pixelCountWithin(std::int32_t width,
                      std::int32_t height,
                      std::uint64_t maximum,
                      std::uint64_t &pixelCount) noexcept
{
    if (width <= 0 || height <= 0) {
        return false;
    }
    pixelCount = static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height);
    return pixelCount <= maximum;
}

bool isContinuationByte(std::uint8_t value) noexcept
{
    return (value & 0xc0U) == 0x80U;
}

bool isValidUtf8(std::string_view value) noexcept
{
    const auto *bytes = reinterpret_cast<const std::uint8_t *>(value.data());
    std::size_t index = 0;
    while (index < value.size()) {
        const std::uint8_t first = bytes[index++];
        if (first <= 0x7fU) {
            continue;
        }
        if (first >= 0xc2U && first <= 0xdfU) {
            if (index >= value.size() || !isContinuationByte(bytes[index++])) {
                return false;
            }
            continue;
        }
        if (first >= 0xe0U && first <= 0xefU) {
            if (index + 1 >= value.size()) {
                return false;
            }
            const std::uint8_t second = bytes[index++];
            const std::uint8_t third = bytes[index++];
            if (!isContinuationByte(third)
                || (first == 0xe0U && (second < 0xa0U || second > 0xbfU))
                || (first == 0xedU && (second < 0x80U || second > 0x9fU))
                || (first != 0xe0U && first != 0xedU && !isContinuationByte(second))) {
                return false;
            }
            continue;
        }
        if (first >= 0xf0U && first <= 0xf4U) {
            if (index + 2 >= value.size()) {
                return false;
            }
            const std::uint8_t second = bytes[index++];
            const std::uint8_t third = bytes[index++];
            const std::uint8_t fourth = bytes[index++];
            if (!isContinuationByte(third) || !isContinuationByte(fourth)
                || (first == 0xf0U && (second < 0x90U || second > 0xbfU))
                || (first == 0xf4U && (second < 0x80U || second > 0x8fU))
                || (first != 0xf0U && first != 0xf4U && !isContinuationByte(second))) {
                return false;
            }
            continue;
        }
        return false;
    }
    return true;
}

IiscError trackString(const std::string &value,
                      const SerializationLimits &limits,
                      LimitTotals &totals,
                      std::optional<std::uint32_t> maximumStringBytes = std::nullopt)
{
    if (!isValidUtf8(value)) {
        return makeError(IiscErrorCode::InvalidDocument, 0,
                         "document strings must contain canonical UTF-8");
    }
    const std::uint64_t size = value.size();
    const std::uint32_t individualMaximum =
        maximumStringBytes.value_or(limits.maximumStringBytes);
    if (size > std::numeric_limits<std::uint32_t>::max()
        || size > individualMaximum
        || !addWithin(totals.stringBytes, size, limits.maximumTotalStringBytes)) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "document string bytes exceed the configured limits");
    }
    return {};
}

IiscError checkDocumentLimits(const Document &document,
                              const SerializationLimits &limits, LimitTotals *output = nullptr)
{
    std::uint64_t timelineStringBytes = 0;
    if (document.sequenceMedia.size() > limits.maximumTimelineMediaAssets ||
        document.sequenceMedia.size() > std::numeric_limits<std::uint32_t>::max())
        return makeError(IiscErrorCode::LimitExceeded, 0, "sequence media count exceeds the configured limit");
    std::uint64_t mediaBytes = 0;
    for (const auto &media : document.sequenceMedia)
        if (!media.bytes || !addWithin(mediaBytes, media.bytes->size(),
                std::min(limits.maximumTimelineMediaBytes, limits.maximumContainerBytes)))
            return makeError(IiscErrorCode::LimitExceeded, 0, "owned sequence media exceed the configured limit");
    if (document.sequenceProject) {
        if (auto error = detail::measureTimelineStrings(*document.sequenceProject, limits, timelineStringBytes);
            error.code != IiscErrorCode::None) return error;
        auto encoded = detail::encodeTimelineProject(*document.sequenceProject, limits);
        if (encoded.error.code != IiscErrorCode::None) return std::move(encoded.error);
    }
    if (document.artboards.size() > limits.maximumArtboards
        || document.artboards.size() > std::numeric_limits<std::uint32_t>::max())
        return makeError(IiscErrorCode::LimitExceeded, 0, "artboard count exceeds the configured limit");
    if (document.assets.size() > limits.maximumAssets
        || document.assets.size() > std::numeric_limits<std::uint32_t>::max()) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "asset count exceeds the configured limit");
    }
    if (document.layers.size() > limits.maximumLayers
        || document.layers.size() > std::numeric_limits<std::uint32_t>::max()) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "layer count exceeds the configured limit");
    }
    if (document.notes.size() > limits.maximumDocumentNotes ||
        document.notes.size() > std::numeric_limits<std::uint32_t>::max())
        return makeError(IiscErrorCode::LimitExceeded, 0, "document note count exceeds the configured limit");
    if (document.countGroups.size()>limits.maximumDocumentCountGroups ||
        document.countGroups.size()>std::numeric_limits<std::uint32_t>::max())
        return makeError(IiscErrorCode::LimitExceeded,0,"document count group count exceeds the configured limit");
    std::uint64_t countMarkers=0;
    for (const auto &group:document.countGroups) {
        if (group.markers.size()>limits.maximumDocumentCountMarkers-countMarkers)
            return makeError(IiscErrorCode::LimitExceeded,0,"document count marker count exceeds the configured limit");
        countMarkers+=group.markers.size();
    }
    if (document.frames.size() > limits.maximumFrames) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "owned frame count exceeds the configured limit");
    }
    if (document.audioAssets.size() > limits.maximumAudioAssets
        || document.audioTracks.size() > limits.maximumAudioTracks) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "audio asset or track count exceeds the configured limit");
    }

    std::uint64_t canvasPixels = 0;
    if (!pixelCountWithin(document.extent.width,
                          document.extent.height,
                          limits.maximumCanvasPixels,
                          canvasPixels)) {
        return makeError(IiscErrorCode::LimitExceeded, 0,
                         "canvas pixel count exceeds the configured limit");
    }

    LimitTotals totals;
    for (const auto &note : document.notes)
        for (const auto *value : {&note.id, &note.text, &note.author})
            if (auto error=trackString(*value,limits,totals); error.code!=IiscErrorCode::None) return error;
    for (const auto &group:document.countGroups) {
        for (const auto *value:{&group.id,&group.name})
            if (auto error=trackString(*value,limits,totals);error.code!=IiscErrorCode::None) return error;
        for (const auto &marker:group.markers)
            if (auto error=trackString(marker.id,limits,totals);error.code!=IiscErrorCode::None) return error;
    }
    if (document.measurementScale)
        if (auto error=trackString(document.measurementScale->logicalUnit,limits,totals);error.code!=IiscErrorCode::None) return error;
    if (document.workPathAssetId)
        if (auto error=trackString(*document.workPathAssetId,limits,totals);error.code!=IiscErrorCode::None) return error;
    if (document.colorEncoding) {
        for (const auto *profile:{&document.colorEncoding->working,&document.colorEncoding->preview}) {
            if (auto error=trackString(profile->id,limits,totals);error.code!=IiscErrorCode::None) return error;
            if (!addWithin(totals.colorProfileBytes,profile->bytes.size(),limits.maximumColorProfileBytes))
                return makeError(IiscErrorCode::LimitExceeded,0,"document color profiles exceed the configured limit");
        }
        for (const auto &ink:document.colorEncoding->channels)
            if (auto error=trackString(ink.name,limits,totals);error.code!=IiscErrorCode::None) return error;
    }
    if (!addWithin(totals.stringBytes, timelineStringBytes, limits.maximumTotalStringBytes))
        return makeError(IiscErrorCode::LimitExceeded, 0, "document string bytes exceed the configured limits");
    for (const auto &media : document.sequenceMedia)
        for (const auto *text : {&media.id, &media.mediaType})
            if (auto error = trackString(*text, limits, totals); error.code != IiscErrorCode::None) return error;
    const auto &relations = document.relations;
    if (relations.selections.channels().size() > limits.maximumSelectionChannels ||
        relations.groups.groups().size() > limits.maximumLayerGroups ||
        relations.groups.memberships().size() > limits.maximumLayers ||
        relations.links.edges().size() > limits.maximumLayerLinks ||
        relations.locks.layers().size() > limits.maximumLayers ||
        relations.locks.groups().size() > limits.maximumLayerGroups ||
        relations.slices.size() > limits.maximumLayerSlices || relations.guides.size() > limits.maximumGuides)
        return makeError(IiscErrorCode::LimitExceeded, 0, "selection or relationship count exceeds the configured limit");
    const auto track = [&](const std::string &value) { return trackString(value, limits, totals); };
    for (const auto &channel : relations.selections.channels()) {
        for (const auto *value : {&channel.id, &channel.name})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
        if (!channel.mask || !addWithin(totals.selectionTiles,channel.mask->tile_count(),limits.maximumSelectionTiles) ||
            !addWithin(totals.selectionDenseBytes,channel.mask->dense_bytes(),limits.maximumSelectionDenseBytes))
            return makeError(IiscErrorCode::LimitExceeded, 0, "selection mask exceeds the configured limit");
    }
    for (const auto &group : relations.groups.groups()) {
        for (const auto *value : {&group.id,&group.name,&group.parentId,&group.emptyAboveLayerId})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
        if (group.vectorMask)
            if (auto error=track(group.vectorMask->assetId); error.code!=IiscErrorCode::None) return error;
        if (group.mask && (!group.mask->coverage ||
            !addWithin(totals.selectionTiles,group.mask->coverage->tile_count(),limits.maximumSelectionTiles) ||
            !addWithin(totals.selectionDenseBytes,group.mask->coverage->dense_bytes(),limits.maximumSelectionDenseBytes)))
            return makeError(IiscErrorCode::LimitExceeded, 0, "group mask exceeds the configured limit");
        if (group.appearance.styles.effects.size()>limits.maximumStylesPerLayer ||
            !addWithin(totals.layerStyles,group.appearance.styles.effects.size(),limits.maximumTotalLayerStyles))
            return makeError(IiscErrorCode::LimitExceeded, 0, "group styles exceed the configured limit");
    }
    for (const auto &membership : relations.groups.memberships())
        for (const auto *value : {&membership.layerId,&membership.groupId})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
    for (const auto &link : relations.links.edges())
        for (const auto *value : {&link.first,&link.second})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
    for (const auto &slice : relations.slices)
        for (const auto *value : {&slice.id,&slice.layerId})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
    for (const auto &guide : relations.guides)
        for (const auto *value : {&guide.id,&guide.artboardId})
            if (auto error=track(*value); error.code!=IiscErrorCode::None) return error;
    for (const auto *entries : {&relations.locks.layers(),&relations.locks.groups()})
        for (const auto &entry : *entries)
            if (auto error=track(entry.id); error.code!=IiscErrorCode::None) return error;
    for (const auto &a : document.artboards) {
        std::uint64_t pixels = 0;
        if (!pixelCountWithin(a.region.extent.width, a.region.extent.height, limits.maximumCanvasPixels, pixels))
            return makeError(IiscErrorCode::LimitExceeded, 0, "artboard pixel count exceeds the configured limit");
        for (const auto *value : {&a.id, &a.name}) {
            auto error = trackString(*value, limits, totals);
            if (error.code != IiscErrorCode::None) return error;
        }
    }
    for (const auto &layer : document.layers) {
        if (const auto &id = layerProperties(layer).artboardId; id) {
            auto error = trackString(*id, limits, totals);
            if (error.code != IiscErrorCode::None) return error;
        }
    }
    if (document.formatVersion.minor >= 5) {
        if (auto error = trackString(authorshipDump(document.authorship), limits, totals,
                DocumentAuthorship::MaximumBytes); error.code != IiscErrorCode::None) {
            return error;
        }
    }
    for (const AudioAsset &asset : document.audioAssets) {
        if (IiscError error = trackString(asset.id, limits, totals);
            error.code != IiscErrorCode::None) {
            return error;
        }
        if (!addWithin(totals.audioSamples, asset.samples.size(),
                       std::min(limits.maximumTotalAudioSamples,
                                limits.maximumContainerBytes / 2))) {
            return makeError(IiscErrorCode::LimitExceeded, 0,
                             "audio sample count exceeds the configured limit");
        }
    }
    for (const AudioTrackLayer &track : document.audioTracks) {
        for (const std::string *value : {&track.id, &track.name}) {
            if (IiscError error = trackString(*value, limits, totals);
                error.code != IiscErrorCode::None) {
                return error;
            }
        }
        if (track.clips.size() > std::numeric_limits<std::uint32_t>::max()
            || !addWithin(totals.audioClips, track.clips.size(),
                          limits.maximumTotalAudioClips)) {
            return makeError(IiscErrorCode::LimitExceeded, 0,
                             "audio clip count exceeds the configured limit");
        }
        for (const AudioClip &clip : track.clips) {
            for (const std::string *value : {&clip.id, &clip.name, &clip.assetId}) {
                if (IiscError error = trackString(*value, limits, totals);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
    }
    for (const Asset &asset : document.assets) {
        if (IiscError error = trackString(assetId(asset), limits, totals);
            error.code != IiscErrorCode::None) {
            return error;
        }
        if (const auto *fill = std::get_if<FillLayerContent>(&asset)) {
            std::uint64_t pixels=0;
            if (!pixelCountWithin(fill->extent.width,fill->extent.height,limits.maximumCanvasPixels,pixels) ||
                fill->stops.size()>256 ||
                !addWithin(totals.fillGradientStops,fill->stops.size(),limits.maximumTotalFillGradientStops))
                return makeError(IiscErrorCode::LimitExceeded,0,"fill extent or gradient stop budget exceeded");
            if (auto error=trackString(fill->patternAssetId,limits,totals); error.code!=IiscErrorCode::None) return error;
            continue;
        }
        if (const auto *adjustment = std::get_if<AdjustmentLayerContent>(&asset)) {
            std::uint64_t pixels=0;
            if (!pixelCountWithin(adjustment->extent.width,adjustment->extent.height,limits.maximumCanvasPixels,pixels))
                return makeError(IiscErrorCode::LimitExceeded,0,"adjustment extent exceeds the canvas budget");
            continue;
        }
        if (const auto *linked = std::get_if<LinkedCanvasAsset>(&asset)) {
            if (!limits.maximumEmbeddedCanvasDepth ||
                !addWithin(totals.embeddedCanvasBytes, linked->document.size(), limits.maximumEmbeddedCanvasBytes))
                return makeError(IiscErrorCode::LimitExceeded, 0, "embedded canvas depth or byte budget exceeded");
            auto nestedLimits = limits;
            --nestedLimits.maximumEmbeddedCanvasDepth;
            const auto nested = decodeIisc(linked->document, nestedLimits);
            if (!nested.ok()) return makeError(nested.error.code, 0, "embedded canvas: " + nested.error.message);
            if (linked->frame >= nested.document.timeline.frameCount)
                return makeError(IiscErrorCode::InvalidDocument, 0, "embedded canvas frame is out of range");
            // Artboards can extend the rendered view beyond the base canvas;
            // check the union at every level using the caller's same budget.
            const auto view = documentViewRegion(nested.document);
            std::uint64_t viewPixels = 0;
            if (!pixelCountWithin(view.extent.width, view.extent.height,
                                  limits.maximumCanvasPixels, viewPixels))
                return makeError(IiscErrorCode::LimitExceeded, 0, "embedded canvas view exceeds the pixel budget");
            continue;
        }
        if (const auto *raster = std::get_if<RasterAsset>(&asset)) {
            if (raster->textSource) for (const auto* text:{&raster->textSource->text,&raster->textSource->fontFamily})
                if (auto error=trackString(*text,limits,totals);error.code!=IiscErrorCode::None) return error;
            if (raster->scene3D && !addWithin(totals.scene3DBytes,raster->scene3D->size(),
                    std::min(limits.maximumScene3DBytes,limits.maximumContainerBytes)))
                return makeError(IiscErrorCode::LimitExceeded,0,"3D source archives exceed the configured byte limit");
            if (raster->nativeColor &&
                (!addWithin(totals.nativeColorBytes,raster->nativeColor->samples.size(),limits.maximumNativeColorBytes) ||
                 raster->nativeColor->preview.size()>std::numeric_limits<std::uint64_t>::max()/4 ||
                 !addWithin(totals.nativeColorBytes,std::uint64_t(raster->nativeColor->preview.size())*4,limits.maximumNativeColorBytes)))
                return makeError(IiscErrorCode::LimitExceeded,0,"native color channels exceed the configured byte limit");
            if (raster->nativeMask &&
                (!addWithin(totals.nativeColorBytes,raster->nativeMask->samples.size(),limits.maximumNativeColorBytes) ||
                 raster->nativeMask->preview.size()>std::numeric_limits<std::uint64_t>::max()/4 ||
                 !addWithin(totals.nativeColorBytes,std::uint64_t(raster->nativeMask->preview.size())*4,limits.maximumNativeColorBytes)))
                return makeError(IiscErrorCode::LimitExceeded,0,"native mask coverage exceeds the configured byte limit");
            const std::uint64_t pixels = raster->pixels.pixels.size();
            if (!addWithin(totals.rasterPixels,
                           pixels,
                           limits.maximumTotalRasterPixels)) {
                return makeError(IiscErrorCode::LimitExceeded, 0,
                                 "raster pixel count exceeds the configured limit");
            }
            continue;
        }

        if (const auto *chunked = std::get_if<ChunkedRasterAsset>(&asset)) {
            if (!addWithin(totals.rasterChunks,
                           chunked->chunks.size(),
                           limits.maximumRasterChunks)) {
                return makeError(IiscErrorCode::LimitExceeded, 0,
                                 "raster chunk count exceeds the configured limit");
            }
            for (const RasterChunk &chunk : chunked->chunks) {
                if (!addWithin(totals.rasterPixels,
                               chunk.pixels.pixels.size(),
                               limits.maximumTotalRasterPixels)) {
                    return makeError(IiscErrorCode::LimitExceeded, 0,
                                     "raster pixel count exceeds the configured limit");
                }
            }
            continue;
        }

        if (const auto *video = std::get_if<VideoAsset>(&asset)) {
            if (!addWithin(totals.videoFrames, video->frames.size(), limits.maximumTotalVideoFrames)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "video frame count exceeds the configured limit");
            }
            for (const auto &frame : video->frames) {
                if (!addWithin(totals.rasterPixels, frame.pixels.size(), limits.maximumTotalRasterPixels)) {
                    return makeError(IiscErrorCode::LimitExceeded, 0, "video pixels exceed the total raster pixel limit");
                }
            }
            continue;
        }

        if (const auto *mlsd = std::get_if<MlsdAsset>(&asset)) {
            if (!addWithin(totals.mlsdSegments, mlsd->segments.size(), limits.maximumMlsdSegments)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "mlsd sample budget exceeded");
            }
            for (const auto &line:mlsd->segments) {
                if (auto error=trackString(line.id,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
            continue;
        }
        if (const auto *canny = std::get_if<CannyAsset>(&asset)) {
            if (!addWithin(totals.cannySamples, canny->mask.size(), limits.maximumCannySamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "canny sample budget exceeded");
            }
            continue;
        }
        if (const auto *scribble = std::get_if<ScribbleAsset>(&asset)) {
            if (!addWithin(totals.scribbleSamples, scribble->mask.size(), limits.maximumScribbleSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "scribble sample budget exceeded");
            }
            continue;
        }
        if (const auto *lineArt = std::get_if<LineArtAsset>(&asset)) {
            if (!addWithin(totals.lineArtSamples, lineArt->coverage.size(), limits.maximumLineArtSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "lineArt sample budget exceeded");
            }
            continue;
        }
        if (const auto *normalMap = std::get_if<NormalMapAsset>(&asset)) {
            if (!addWithin(totals.normalMapSamples, normalMap->samples.size(), limits.maximumNormalMapSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "normalMap sample budget exceeded");
            }
            continue;
        }
        if (const auto *shuffle = std::get_if<ShuffleAsset>(&asset)) {
            if (!addWithin(totals.shuffleSamples, shuffle->colors.size(), limits.maximumShuffleSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "shuffle sample budget exceeded");
            }
            continue;
        }
        if (const auto *tile = std::get_if<TileAsset>(&asset)) {
            if (!addWithin(totals.tileSamples, tile->colors.size(), limits.maximumTileSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "tile sample budget exceeded");
            }
            continue;
        }
        if (const auto *reference = std::get_if<ReferenceAsset>(&asset)) {
            if (!addWithin(totals.referenceSamples, reference->colors.size(), limits.maximumReferenceSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "reference sample budget exceeded");
            }
            continue;
        }
        if (const auto *ipAdapter = std::get_if<IpAdapterAsset>(&asset)) {
            if (!addWithin(totals.ipAdapterValues,ipAdapter->conditional.values.size(),limits.maximumIpAdapterValues)
                || (ipAdapter->unconditional && !addWithin(totals.ipAdapterValues,ipAdapter->unconditional->values.size(),limits.maximumIpAdapterValues)))
                return makeError(IiscErrorCode::LimitExceeded,0,"IP-Adapter value budget exceeded");
            const auto &d=ipAdapter->descriptor;
            for (const auto *text:{&d.encoderId,&d.encoderRevision,&d.adapterId,&d.adapterRevision,&d.baseModelId,&d.preprocessingId})
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            continue;
        }
        if (const auto *depth = std::get_if<DepthAsset>(&asset)) {
            if (!addWithin(totals.depthSamples, depth->values.size(), limits.maximumDepthSamples)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "depth sample budget exceeded");
            }
            continue;
        }
        if (const auto *pose = std::get_if<PoseAsset>(&asset)) {
            if (!addWithin(totals.posePeople, pose->people.size(), limits.maximumPosePeople)) {
                return makeError(IiscErrorCode::LimitExceeded,0,"pose person budget exceeded");
            }
            for (const auto &person : pose->people) {
                for (const auto *text : {&person.id,&person.name,&person.trackId}) {
                    if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
                }
                if (!addWithin(totals.poseExpressions,person.expressions.size(),limits.maximumPoseExpressions)) return makeError(IiscErrorCode::LimitExceeded,0,"pose expression budget exceeded");
                for (const auto &expression:person.expressions) {
                    for (const auto *text : {&expression.id,&expression.name}) {
                        if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
                    }
                    if (!addWithin(totals.poseDeltas,expression.deltas.size(),limits.maximumPoseDeltas)) return makeError(IiscErrorCode::LimitExceeded,0,"pose delta budget exceeded");
                }
            }
            continue;
        }
        const VectorAsset &vector = std::get<VectorAsset>(asset);
        std::uint64_t viewportPixels = 0;
        if (!pixelCountWithin(vector.viewport.width,
                              vector.viewport.height,
                              limits.maximumCanvasPixels,
                              viewportPixels)) {
            return makeError(IiscErrorCode::LimitExceeded, 0,
                             "vector viewport exceeds the configured canvas limit");
        }
        if (!addWithin(totals.vectorPaths,
                       vector.paths.size(),
                       limits.maximumTotalVectorPaths)) {
            return makeError(IiscErrorCode::LimitExceeded, 0,
                             "vector path count exceeds the configured limit");
        }
        for (const VectorPath &path : vector.paths) {
            if (path.commands.size() > std::numeric_limits<std::uint32_t>::max()
                || !addWithin(totals.pathCommands,
                              path.commands.size(),
                              limits.maximumTotalPathCommands)) {
                return makeError(IiscErrorCode::LimitExceeded, 0,
                                 "vector command count exceeds the configured limit");
            }
        }
        if (vector.shape && !addWithin(totals.shapeNodes,vector.shape->nodes.size(),limits.maximumTotalShapeNodes))
            return makeError(IiscErrorCode::LimitExceeded,0,"shape expression node budget exceeded");
    }

    std::unordered_map<std::string_view, std::uint64_t> keyframeCountsByLayer;
    keyframeCountsByLayer.reserve(document.layers.size());
    for (const Layer &layer : document.layers) {
        const LayerProperties &properties = layerProperties(layer);
        const auto &appearance = properties.appearance;
        if (appearance.styles.effects.size()>limits.maximumStylesPerLayer ||
            !addWithin(totals.layerStyles,appearance.styles.effects.size(),limits.maximumTotalLayerStyles))
            return makeError(IiscErrorCode::LimitExceeded,0,"layer style budget exceeded");
        if (appearance.filters.size() > limits.maximumFiltersPerLayer
            || !addWithin(totals.layerFilters, appearance.filters.size(), limits.maximumTotalLayerFilters))
            return makeError(IiscErrorCode::LimitExceeded, 0, "layer filter budget exceeded");
        for (const auto *mask : {&appearance.rasterMask, &appearance.vectorMask, &appearance.filterMask})
            if (*mask) if (auto error = trackString((*mask)->assetId, limits, totals); error.code != IiscErrorCode::None) return error;
        if (appearance.maskStack.size() > limits.maximumMaskStackEntriesPerLayer
            || !addWithin(totals.maskStackEntries, appearance.maskStack.size(), limits.maximumTotalMaskStackEntries))
            return makeError(IiscErrorCode::LimitExceeded, 0, "mask stack budget exceeded");
        for (const auto &entry : appearance.maskStack)
            for (const auto *value : {&entry.id, &entry.name, &entry.mask.assetId})
                if (auto error = trackString(*value, limits, totals); error.code != IiscErrorCode::None) return error;
        for (const auto &filter : appearance.filters)
            if (auto error = trackString(filter.name, limits, totals); error.code != IiscErrorCode::None) return error;
        if (const auto *mlsd = std::get_if<MlsdLayer>(&layer)) {
            for (const auto *text : {&mlsd->control.modelId,&mlsd->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *canny = std::get_if<CannyLayer>(&layer)) {
            for (const auto *text : {&canny->control.modelId,&canny->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *scribble = std::get_if<ScribbleLayer>(&layer)) {
            for (const auto *text : {&scribble->control.modelId,&scribble->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *lineArt = std::get_if<LineArtLayer>(&layer)) {
            for (const auto *text : {&lineArt->control.modelId,&lineArt->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *normalMap = std::get_if<NormalMapLayer>(&layer)) {
            for (const auto *text : {&normalMap->control.modelId,&normalMap->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *shuffle = std::get_if<ShuffleLayer>(&layer)) {
            for (const auto *text : {&shuffle->control.modelId,&shuffle->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *tile = std::get_if<TileLayer>(&layer)) {
            for (const auto *text : {&tile->control.modelId,&tile->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *reference = std::get_if<ReferenceLayer>(&layer)) {
            for (const auto *text : {&reference->control.modelId,&reference->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *ipAdapter = std::get_if<IpAdapterLayer>(&layer)) {
            for (const auto *text:{&ipAdapter->control.modelId,&ipAdapter->control.modelRevision})
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
        }
        if (const auto *depth = std::get_if<DepthLayer>(&layer)) {
            for (const auto *text : {&depth->control.modelId,&depth->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *pose = std::get_if<PoseLayer>(&layer)) {
            for (const auto *text : {&pose->control.modelId,&pose->control.modelRevision}) {
                if (auto error=trackString(*text,limits,totals); error.code!=IiscErrorCode::None) return error;
            }
        }
        if (const auto *semantic = std::get_if<SemanticSegmentLayer>(&layer)) {
            const auto &value = semantic->segmentation;
            if (!addWithin(totals.semanticClasses, value.taxonomy.classes.size(), limits.maximumSemanticClasses)
                || !addWithin(totals.semanticRegions, value.regions.size(), limits.maximumSemanticRegions)) {
                return makeError(IiscErrorCode::LimitExceeded, 0, "semantic class or region count exceeds its limit");
            }
            std::vector<const std::string *> strings{&semantic->control.modelId, &semantic->control.modelRevision,
                &value.taxonomy.id, &value.taxonomy.version, &value.taxonomy.sourceUri};
            for (const auto &entry : value.taxonomy.classes) {
                if (!addWithin(totals.semanticEntries, entry.aliases.size(), limits.maximumSemanticEntries)) {
                    return makeError(IiscErrorCode::LimitExceeded, 0, "semantic alias count exceeds its limit");
                }
                for (const auto *text : {&entry.key, &entry.name, &entry.description, &entry.category, &entry.externalId}) { strings.push_back(text); }
                for (const auto &alias : entry.aliases) { strings.push_back(&alias); }
            }
            for (const auto &region : value.regions) {
                if (!addWithin(totals.semanticEntries, region.attributes.size(), limits.maximumSemanticEntries)) {
                    return makeError(IiscErrorCode::LimitExceeded, 0, "semantic attribute count exceeds its limit");
                }
                for (const auto *text : {&region.name, &region.description, &region.generator, &region.sourceReference}) { strings.push_back(text); }
                for (const auto &attribute : region.attributes) { strings.push_back(&attribute.key); strings.push_back(&attribute.value); }
            }
            for (const auto *text : strings) {
                if (auto error = trackString(*text, limits, totals); error.code != IiscErrorCode::None) { return error; }
            }
        }
        if (properties.motion.size() > std::numeric_limits<std::uint32_t>::max()
            || !addWithin(totals.motionKeyframes, properties.motion.size(), limits.maximumTotalMotionKeyframes)) {
            return makeError(IiscErrorCode::LimitExceeded, 0, "motion key count exceeds the configured limit");
        }
        if (const auto *video=std::get_if<VideoLayer>(&layer)) {
            if (video->playback.frameMap.size()>std::numeric_limits<std::uint32_t>::max() ||
                video->playback.editedFrames.size()>std::numeric_limits<std::uint32_t>::max() ||
                !addWithin(totals.videoFrameMappings,video->playback.frameMap.size(),limits.maximumTotalVideoFrameMappings) ||
                !addWithin(totals.videoFrameMappings,video->playback.editedFrames.size(),limits.maximumTotalVideoFrameMappings))
                return makeError(IiscErrorCode::LimitExceeded,0,"video frame mapping exceeds the configured limit");
            for (const auto &entry:video->playback.editedFrames)
                if (auto error=trackString(entry.assetId,limits,totals);error.code!=IiscErrorCode::None) return error;
        }
        if (const auto *video=std::get_if<DynamicBitmapLayer>(&layer)) {
            if (video->originalFrames.size()>std::numeric_limits<std::uint32_t>::max() ||
                !addWithin(totals.videoFrameMappings,video->originalFrames.size(),limits.maximumTotalVideoFrameMappings))
                return makeError(IiscErrorCode::LimitExceeded,0,"original video frames exceed the configured limit");
            for (const auto &entry:video->originalFrames)
                if (auto error=trackString(entry.assetId,limits,totals);error.code!=IiscErrorCode::None) return error;
            if (video->sourceFootage) {
                if (video->sourceFootage->frames.size()>std::numeric_limits<std::uint32_t>::max() ||
                    !addWithin(totals.videoFrameMappings,video->sourceFootage->frames.size(),limits.maximumTotalVideoFrameMappings))
                    return makeError(IiscErrorCode::LimitExceeded,0,"original video footage exceeds the configured limit");
                for (const auto &id:video->sourceFootage->frames)
                    if (auto error=trackString(id,limits,totals);error.code!=IiscErrorCode::None) return error;
            }
        }
        for (const std::string *value : {&properties.id, &properties.name}) {
            if (IiscError error = trackString(*value, limits, totals);
                error.code != IiscErrorCode::None) {
                return error;
            }
        }
        if (const auto *source = staticLayerSource(layer)) {
            if (IiscError error = trackString(source->assetId, limits, totals);
                error.code != IiscErrorCode::None) {
                return error;
            }
            continue;
        }
        keyframeCountsByLayer.emplace(properties.id, 0);
    }

    for (const Frame &frame : document.frames) {
        if (!addWithin(totals.keyframes,
                       frame.keyframes.size(),
                       limits.maximumTotalKeyframes)) {
            return makeError(IiscErrorCode::LimitExceeded, 0,
                             "keyframe count exceeds the configured limit");
        }
        for (const Keyframe &keyframe : frame.keyframes) {
            const auto layer = keyframeCountsByLayer.find(keyframe.layerId);
            if (layer == keyframeCountsByLayer.end()) {
                return makeError(IiscErrorCode::InvalidDocument, 0,
                                 "frame keyframe references a non-keyframed layer");
            }
            if (layer->second == std::numeric_limits<std::uint32_t>::max()) {
                return makeError(IiscErrorCode::LimitExceeded, 0,
                                 "per-layer keyframe count exceeds the canonical format");
            }
            ++layer->second;
            if (IiscError error = trackString(keyframe.layerId, limits, totals);
                error.code != IiscErrorCode::None) {
                return error;
            }
            if (IiscError error = trackString(keyframe.assetId, limits, totals);
                error.code != IiscErrorCode::None) {
                return error;
            }
        }
    }

    if (document.stableDiffusionMetadata) {
        const StableDiffusionMetadata &metadata = *document.stableDiffusionMetadata;
        const auto trackMetadataString = [&](const std::string &value) {
            return trackString(value,
                               limits,
                               totals,
                               limits.maximumMetadataStringBytes);
        };
        const auto trackMetadataCount = [&](std::size_t count) {
            if (count > std::numeric_limits<std::uint32_t>::max()
                || !addWithin(totals.metadataEntries,
                              count,
                              limits.maximumMetadataEntries)) {
                return makeError(IiscErrorCode::LimitExceeded, 0,
                                 "generation metadata entry count exceeds the configured limit");
            }
            return IiscError{};
        };

        for (const std::string *value : {
                 &metadata.positivePrompt,
                 &metadata.negativePrompt,
                 &metadata.software,
                 &metadata.softwareVersion,
                 &metadata.createdAt,
                 &metadata.generationParametersText,
                 &metadata.comfyUi.promptJson,
                 &metadata.comfyUi.workflowJson,
             }) {
            if (IiscError error = trackMetadataString(*value);
                error.code != IiscErrorCode::None) {
                return error;
            }
        }

        for (std::size_t count : {
                 metadata.samplingPasses.size(),
                 metadata.models.size(),
                 metadata.loras.size(),
                 metadata.comfyUi.extraPngInfo.size(),
                 metadata.extraParameters.size(),
             }) {
            if (IiscError error = trackMetadataCount(count);
                error.code != IiscErrorCode::None) {
                return error;
            }
        }
        for (const StableDiffusionSamplingPass &pass : metadata.samplingPasses) {
            for (const std::string *value : {
                     &pass.nodeId, &pass.samplerName, &pass.scheduler,
                 }) {
                if (IiscError error = trackMetadataString(*value);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
        for (const StableDiffusionModelResource &model : metadata.models) {
            for (const std::string *value : {
                     &model.role, &model.name, &model.hash, &model.hashType,
                     &model.uri,
                 }) {
                if (IiscError error = trackMetadataString(*value);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
        for (const StableDiffusionLora &lora : metadata.loras) {
            for (const std::string *value : {&lora.name, &lora.hash}) {
                if (IiscError error = trackMetadataString(*value);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
        for (const StableDiffusionMetadataEntry &entry
             : metadata.comfyUi.extraPngInfo) {
            for (const std::string *value : {&entry.key, &entry.value}) {
                if (IiscError error = trackMetadataString(*value);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
        for (const StableDiffusionMetadataEntry &entry : metadata.extraParameters) {
            for (const std::string *value : {&entry.key, &entry.value}) {
                if (IiscError error = trackMetadataString(*value);
                    error.code != IiscErrorCode::None) {
                    return error;
                }
            }
        }
    }
    if (document.publicationMetadata) {
        const auto &m = *document.publicationMetadata;
        if (m.canvases.size() > UINT32_MAX || m.settings.size() > UINT32_MAX
            || !addWithin(totals.metadataEntries,m.canvases.size(),limits.maximumMetadataEntries)
            || !addWithin(totals.metadataEntries,m.settings.size(),limits.maximumMetadataEntries))
            return makeError(IiscErrorCode::LimitExceeded,0,"publication metadata entry count exceeds the configured limit");
        const auto track = [&](const std::string &s) { return trackString(s,limits,totals,limits.maximumMetadataStringBytes); };
        for (const auto *s : {&m.title,&m.description,&m.coverArtboardId})
            if (auto e=track(*s); e.code!=IiscErrorCode::None) return e;
        for (const auto &canvas : m.canvases)
            for (const auto *s : {&canvas.artboardId,&canvas.caption,&canvas.alternativeText})
                if (auto e=track(*s); e.code!=IiscErrorCode::None) return e;
        for (const auto &[key,value] : m.settings) {
            if (auto e=track(key); e.code!=IiscErrorCode::None) return e;
            if (const auto *s=std::get_if<std::string>(&value))
                if (auto e=track(*s); e.code!=IiscErrorCode::None) return e;
        }
    }
    if (output) *output = totals;
    return {};
}

std::uint32_t crc32(std::span<const std::uint8_t> bytes) noexcept
{
    std::uint32_t crc = 0xffffffffU;
    for (const std::uint8_t byte : bytes) {
        crc ^= byte;
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0U - (crc & 1U);
            crc = (crc >> 1U) ^ (0xedb88320U & mask);
        }
    }
    return crc ^ 0xffffffffU;
}

void writePoint(ByteWriter &writer, Point point)
{
    writer.writeDouble(point.x);
    writer.writeDouble(point.y);
}

void writePathCommand(ByteWriter &writer, const PathCommand &command)
{
    std::visit([&](const auto &value) {
        using Command = std::decay_t<decltype(value)>;
        if constexpr (std::is_same_v<Command, MoveTo>) {
            writer.writeU8(0);
            writePoint(writer, value.point);
        } else if constexpr (std::is_same_v<Command, LineTo>) {
            writer.writeU8(1);
            writePoint(writer, value.point);
        } else if constexpr (std::is_same_v<Command, QuadraticTo>) {
            writer.writeU8(2);
            writePoint(writer, value.control);
            writePoint(writer, value.end);
        } else if constexpr (std::is_same_v<Command, CubicTo>) {
            writer.writeU8(3);
            writePoint(writer, value.control1);
            writePoint(writer, value.control2);
            writePoint(writer, value.end);
        } else {
            writer.writeU8(4);
        }
    }, command);
}

std::uint8_t encodedBlendMode(RasterBlendMode mode)
{
    switch (mode) {
    case RasterBlendMode::SourceOver:
        return 0;
    case RasterBlendMode::Multiply:
        return 1;
    case RasterBlendMode::Screen:
        return 2;
    case RasterBlendMode::Overlay:
        return 3;
    case RasterBlendMode::DestinationOut:
        break;
    default:
        return static_cast<std::uint8_t>(static_cast<unsigned>(mode) - 1);
    }
    return 0;
}

void writeLayerAppearance(ByteWriter &writer, const LayerAppearance &a, FormatVersion version)
{
    writer.writeDouble(a.fillOpacity); writer.writeU8(a.clippedToBelow); writer.writeU8(a.blendClippedAsGroup);
    const auto mask = [&](const std::optional<LayerMask> &m) {
        writer.writeU8(m.has_value()); if (!m) return;
        writer.writeString(m->assetId); writer.writeU8(m->enabled); writer.writeU8(m->inverted);
        writer.writeU8(m->linkedToLayer); writer.writeU8(static_cast<std::uint8_t>(m->channel));
        writer.writeDouble(m->density); writer.writeDouble(m->featherRadius); writer.writeDouble(m->outsideCoverage);
        for (auto v : {m->transform.m11, m->transform.m12, m->transform.m21, m->transform.m22,
                      m->transform.translationX, m->transform.translationY}) writer.writeDouble(v);
    };
    mask(a.rasterMask); mask(a.vectorMask); mask(a.filterMask);
    writer.writeU32(static_cast<std::uint32_t>(a.filters.size()));
    const auto field = [&](const auto &value) {
        using T = std::remove_cvref_t<decltype(value)>;
        if constexpr (std::is_same_v<T, double>) writer.writeDouble(value);
        else if constexpr (std::is_same_v<T, bool> || std::is_enum_v<T>) writer.writeU8(static_cast<std::uint8_t>(value));
        else if constexpr (std::is_signed_v<T>) writer.writeI32(value);
        else writer.writeU32(value);
    };
    for (const auto &filter : a.filters) {
        writer.writeString(filter.name); writer.writeU8(filter.enabled); writer.writeDouble(filter.opacity);
        writer.writeU8(encodedBlendMode(filter.blendMode)); writer.writeU8(static_cast<std::uint8_t>(filter.operation.index()));
        std::visit([&](const auto &operation) {
            if constexpr (std::is_same_v<std::decay_t<decltype(operation)>, RasterEffect>)
                detail::visitRasterEffectFields(operation, field);
            else detail::visitColorAdjustmentFields(operation, field);
        }, filter.operation);
    }
    writer.writeU8(a.blendIf.has_value());
    if (a.blendIf) {
        writer.writeU8(static_cast<std::uint8_t>(a.blendIf->channel));
        for (const auto &r : {a.blendIf->source, a.blendIf->backdrop})
            for (auto value : {r.black, r.blackFade, r.whiteFade, r.white}) writer.writeDouble(value);
    }
    if (version.minor >= 21) {
        writer.writeU8(a.maskStackEnabled);
        writer.writeU32(static_cast<std::uint32_t>(a.maskStack.size()));
        for (const auto &entry : a.maskStack) {
            writer.writeString(entry.id); writer.writeString(entry.name);
            writer.writeU8(static_cast<std::uint8_t>(entry.combine)); mask(entry.mask);
        }
    }
    if (version.minor >= 25) {
        writer.writeU32(static_cast<std::uint32_t>(a.styles.effects.size()));
        for (const auto &effect:a.styles.effects) {
            writer.writeU8(static_cast<std::uint8_t>(effect.kind)); writer.writeU8(effect.enabled);
            writer.writeU32(effect.color); writer.writeDouble(effect.opacity); writer.writeDouble(effect.radius);
            writer.writeDouble(effect.offsetX); writer.writeDouble(effect.offsetY);
        }
    }
}

void writeRaster(ByteWriter &writer, const RasterLayer &raster, bool compress = true,
                 bool descriptorOnly = false)
{
    writer.writeI32(raster.width);
    writer.writeI32(raster.height);
    writer.writeU64(raster.pixels.size());

    if (descriptorOnly) {
        writer.writeU8(static_cast<std::uint8_t>(RasterEncoding::RawArgb32));
        writer.writeU64(static_cast<std::uint64_t>(raster.pixels.size()) * 4U);
        return;
    }
    std::uint64_t runCount = 0;
    std::uint32_t priorPixel = 0;
    std::uint32_t priorRunLength = 0;
    if (compress) {
        for (const std::uint32_t pixel : raster.pixels) {
            if (priorRunLength == 0 || pixel != priorPixel
                || priorRunLength == std::numeric_limits<std::uint32_t>::max()) {
                ++runCount;
                priorPixel = pixel;
                priorRunLength = 1;
            } else {
                ++priorRunLength;
            }
        }
    }

    const std::uint64_t rawBytes = static_cast<std::uint64_t>(raster.pixels.size()) * 4U;
    const std::uint64_t runBytes = runCount * 8U;
    if (compress && runBytes < rawBytes) {
        writer.writeU8(static_cast<std::uint8_t>(RasterEncoding::RunLengthArgb32));
        writer.writeU64(runBytes);
        std::uint32_t runPixel = raster.pixels.front();
        std::uint32_t runLength = 0;
        const auto flushRun = [&] {
            writer.writeU32(runLength);
            writer.writeU32(runPixel);
        };
        for (const std::uint32_t pixel : raster.pixels) {
            if (runLength > 0 && (pixel != runPixel
                                  || runLength == std::numeric_limits<std::uint32_t>::max())) {
                flushRun();
                runPixel = pixel;
                runLength = 0;
            }
            ++runLength;
        }
        if (runLength > 0) {
            flushRun();
        }
        return;
    }

    writer.writeU8(static_cast<std::uint8_t>(RasterEncoding::RawArgb32));
    writer.writeU64(rawBytes);
    for (const std::uint32_t pixel : raster.pixels) {
        writer.writeU32(pixel);
    }
}

void writeVector(ByteWriter &writer, const VectorAsset &vector, FormatVersion version)
{
    writer.writeI32(vector.viewport.width);
    writer.writeI32(vector.viewport.height);
    writer.writeU32(static_cast<std::uint32_t>(vector.paths.size()));
    for (const VectorPath &path : vector.paths) {
        writer.writeU32(static_cast<std::uint32_t>(path.commands.size()));
        for (const PathCommand &command : path.commands) {
            writePathCommand(writer, command);
        }
        writer.writeU8(path.fill ? 1U : 0U);
        if (path.fill) {
            writer.writeU32(path.fill->argb);
        }
        writer.writeU8(path.stroke ? 1U : 0U);
        if (path.stroke) {
            writer.writeU32(path.stroke->paint.argb);
            writer.writeDouble(path.stroke->width);
        }
    }
    if (version.minor>=26) {
        writer.writeU8(vector.shape ? 1 : 0);
        if (vector.shape) {
            writer.writeU32(vector.shape->root); writer.writeU32(vector.shape->color);
            writer.writeU32(static_cast<std::uint32_t>(vector.shape->nodes.size()));
            for (const auto &node:vector.shape->nodes) {
                writer.writeU8(static_cast<std::uint8_t>(node.kind));
                writer.writeU32(node.first); writer.writeU32(node.second);
                for (auto value:{node.transform.m11,node.transform.m12,node.transform.m21,node.transform.m22,
                                 node.transform.translationX,node.transform.translationY}) writer.writeDouble(value);
            }
        }
    }
}

void writeChunkedRaster(ByteWriter &writer, const ChunkedRasterAsset &chunked,
                        bool compress = true, bool descriptorOnly = false)
{
    writer.writeU32(static_cast<std::uint32_t>(chunked.chunks.size()));
    for (const RasterChunk &chunk : chunked.chunks) {
        writer.writeI32(chunk.column);
        writer.writeI32(chunk.row);
        writeRaster(writer, chunk.pixels, compress, descriptorOnly);
    }
}

void writeOptionalU32(ByteWriter &writer,
                      const std::optional<std::uint32_t> &value)
{
    writer.writeU8(value ? 1U : 0U);
    if (value) {
        writer.writeU32(*value);
    }
}

void writeOptionalU64(ByteWriter &writer,
                      const std::optional<std::uint64_t> &value)
{
    writer.writeU8(value ? 1U : 0U);
    if (value) {
        writer.writeU64(*value);
    }
}

void writeOptionalDouble(ByteWriter &writer,
                         const std::optional<double> &value)
{
    writer.writeU8(value ? 1U : 0U);
    if (value) {
        writer.writeDouble(*value);
    }
}

void writePoseAsset(ByteWriter &writer, const PoseAsset &asset)
{
    writer.writeI32(asset.viewport.width); writer.writeI32(asset.viewport.height);
    writer.writeU32(static_cast<std::uint32_t>(asset.people.size()));
    for (const auto &person:asset.people) {
        writer.writeString(person.id); writer.writeString(person.name); writer.writeString(person.trackId); writer.writeU8(person.enabled?1:0);
        for (unsigned group=0;group<static_cast<unsigned>(PoseGroup::Count);++group) for (const auto &a:poseAnchors(person,static_cast<PoseGroup>(group))) {
            writer.writeDouble(a.x); writer.writeDouble(a.y); writeOptionalDouble(writer,a.z); writer.writeDouble(a.confidence);
            writer.writeU8(static_cast<std::uint8_t>(a.visibility)); writer.writeU8(a.locked?1:0);
        }
        writer.writeU32(static_cast<std::uint32_t>(person.expressions.size()));
        for (const auto &e:person.expressions) {
            writer.writeString(e.id); writer.writeString(e.name); writer.writeDouble(e.weight);
            writer.writeU32(static_cast<std::uint32_t>(e.deltas.size()));
            for (const auto &d:e.deltas) { writer.writeU8(static_cast<std::uint8_t>(d.group)); writer.writeU32(d.index); writer.writeDouble(d.dx); writer.writeDouble(d.dy); writer.writeDouble(d.dz); }
        }
    }
}

void writeSemanticSegment(ByteWriter &writer, const SemanticSegmentLayer &layer)
{
    const auto &control = layer.control;
    const auto &value = layer.segmentation;
    writer.writeU8(control.enabled ? 1 : 0);
    writer.writeString(control.modelId); writer.writeString(control.modelRevision);
    writer.writeDouble(control.conditioningScale); writer.writeDouble(control.guidanceStart); writer.writeDouble(control.guidanceEnd);
    writer.writeString(value.taxonomy.id); writer.writeString(value.taxonomy.version); writer.writeString(value.taxonomy.sourceUri);
    writer.writeU32(value.voidMaskColor); writer.writeU32(value.voidControlColor);
    writer.writeU32(static_cast<std::uint32_t>(value.taxonomy.classes.size()));
    for (const auto &entry : value.taxonomy.classes) {
        writer.writeU32(entry.id);
        for (const auto *text : {&entry.key, &entry.name, &entry.description, &entry.category, &entry.externalId}) { writer.writeString(*text); }
        writeOptionalU32(writer, entry.parentId); writer.writeU32(entry.controlColor);
        writer.writeU32(static_cast<std::uint32_t>(entry.aliases.size()));
        for (const auto &alias : entry.aliases) { writer.writeString(alias); }
    }
    writer.writeU32(static_cast<std::uint32_t>(value.regions.size()));
    for (const auto &region : value.regions) {
        writer.writeU32(region.id); writer.writeU32(region.classId); writer.writeU32(region.maskColor);
        for (const auto *text : {&region.name, &region.description, &region.generator, &region.sourceReference}) { writer.writeString(*text); }
        writeOptionalU32(writer, region.instanceId); writeOptionalDouble(writer, region.confidence);
        writer.writeU8(static_cast<std::uint8_t>(region.origin));
        writer.writeU32(static_cast<std::uint32_t>(region.attributes.size()));
        for (const auto &attribute : region.attributes) { writer.writeString(attribute.key); writer.writeString(attribute.value); }
    }
}

void writeStableDiffusionMetadata(ByteWriter &writer,
                                  const StableDiffusionMetadata &metadata)
{
    writer.writeString(metadata.positivePrompt);
    writer.writeString(metadata.negativePrompt);
    writer.writeU8(metadata.outputExtent ? 1U : 0U);
    if (metadata.outputExtent) {
        writer.writeU32(metadata.outputExtent->width);
        writer.writeU32(metadata.outputExtent->height);
    }
    writeOptionalU32(writer, metadata.batchSize);
    writeOptionalU32(writer, metadata.clipSkip);

    writer.writeU32(static_cast<std::uint32_t>(metadata.samplingPasses.size()));
    for (const StableDiffusionSamplingPass &pass : metadata.samplingPasses) {
        writer.writeString(pass.nodeId);
        writeOptionalU64(writer, pass.seed);
        writeOptionalU32(writer, pass.steps);
        writeOptionalDouble(writer, pass.cfgScale);
        writer.writeString(pass.samplerName);
        writer.writeString(pass.scheduler);
        writeOptionalDouble(writer, pass.denoiseStrength);
        writeOptionalU32(writer, pass.startStep);
        writeOptionalU32(writer, pass.endStep);
    }

    writer.writeU32(static_cast<std::uint32_t>(metadata.models.size()));
    for (const StableDiffusionModelResource &model : metadata.models) {
        writer.writeString(model.role);
        writer.writeString(model.name);
        writer.writeString(model.hash);
        writer.writeString(model.hashType);
        writer.writeString(model.uri);
    }

    writer.writeU32(static_cast<std::uint32_t>(metadata.loras.size()));
    for (const StableDiffusionLora &lora : metadata.loras) {
        writer.writeString(lora.name);
        writer.writeString(lora.hash);
        writer.writeDouble(lora.modelStrength);
        writer.writeDouble(lora.clipStrength);
    }

    writer.writeString(metadata.software);
    writer.writeString(metadata.softwareVersion);
    writer.writeString(metadata.createdAt);
    writer.writeString(metadata.generationParametersText);
    writer.writeString(metadata.comfyUi.promptJson);
    writer.writeString(metadata.comfyUi.workflowJson);

    writer.writeU32(static_cast<std::uint32_t>(
        metadata.comfyUi.extraPngInfo.size()));
    for (const StableDiffusionMetadataEntry &entry
         : metadata.comfyUi.extraPngInfo) {
        writer.writeString(entry.key);
        writer.writeString(entry.value);
    }

    writer.writeU32(static_cast<std::uint32_t>(metadata.extraParameters.size()));
    for (const StableDiffusionMetadataEntry &entry : metadata.extraParameters) {
        writer.writeString(entry.key);
        writer.writeString(entry.value);
    }
}

bool sameRasterPixels(const RasterLayer &left, const RasterLayer &right)
{
    return left.width == right.width && left.height == right.height
        && left.pixels == right.pixels;
}

bool sameScene3D(const RasterAsset &left,const RasterAsset &right)
{
    return left.scene3D==right.scene3D || (left.scene3D && right.scene3D && *left.scene3D==*right.scene3D);
}
bool sameTextSource(const RasterAsset &left,const RasterAsset &right)
{
    return left.textSource==right.textSource ||
        (left.textSource && right.textSource && *left.textSource==*right.textSource);
}
bool sameNativeColor(const RasterAsset &left,const RasterAsset &right)
{
    return left.nativeColor==right.nativeColor ||
        (left.nativeColor && right.nativeColor && *left.nativeColor==*right.nativeColor);
}
bool sameNativeMask(const RasterAsset &left,const RasterAsset &right)
{
    return left.nativeMask==right.nativeMask ||
        (left.nativeMask && right.nativeMask && *left.nativeMask==*right.nativeMask);
}

bool unchangedAsset(const Asset &asset, const Document *previous)
{
    const Asset *prior = previous ? findAsset(*previous, assetId(asset)) : nullptr;
    if (!prior || prior->index() != asset.index()) {
        return false;
    }
    // A same-document comparison has the identical live asset on both sides.
    // Avoid traversing raster/video payloads when only document metadata changes.
    if (prior == &asset) return true;
    if (const auto *vector=std::get_if<VectorAsset>(&asset))
        return vector_detail::same(*vector,std::get<VectorAsset>(*prior));
    if (const auto *fill = std::get_if<FillLayerContent>(&asset))
        return *fill == std::get<FillLayerContent>(*prior);
    if (const auto *adjustment = std::get_if<AdjustmentLayerContent>(&asset))
        return *adjustment == std::get<AdjustmentLayerContent>(*prior);
    if (const auto *linked = std::get_if<LinkedCanvasAsset>(&asset))
        return *linked == std::get<LinkedCanvasAsset>(*prior);
    if (const auto *mlsd = std::get_if<MlsdAsset>(&asset)) {
        const auto &old = std::get<MlsdAsset>(*prior);
        return mlsd->viewport.width==old.viewport.width && mlsd->viewport.height==old.viewport.height && mlsd->segments==old.segments;
    }
    if (const auto *canny = std::get_if<CannyAsset>(&asset)) {
        const auto &old = std::get<CannyAsset>(*prior);
        return canny->viewport.width==old.viewport.width && canny->viewport.height==old.viewport.height && canny->mask==old.mask;
    }
    if (const auto *scribble = std::get_if<ScribbleAsset>(&asset)) {
        const auto &old = std::get<ScribbleAsset>(*prior);
        return scribble->viewport.width==old.viewport.width && scribble->viewport.height==old.viewport.height && scribble->mask==old.mask;
    }
    if (const auto *lineArt = std::get_if<LineArtAsset>(&asset)) {
        const auto &old = std::get<LineArtAsset>(*prior);
        return lineArt->viewport.width==old.viewport.width && lineArt->viewport.height==old.viewport.height && lineArt->coverage==old.coverage;
    }
    if (const auto *normalMap = std::get_if<NormalMapAsset>(&asset)) {
        const auto &old = std::get<NormalMapAsset>(*prior);
        return normalMap->viewport.width==old.viewport.width && normalMap->viewport.height==old.viewport.height && normalMap->samples==old.samples;
    }
    if (const auto *shuffle = std::get_if<ShuffleAsset>(&asset)) {
        const auto &old = std::get<ShuffleAsset>(*prior);
        return shuffle->viewport.width==old.viewport.width && shuffle->viewport.height==old.viewport.height && shuffle->colors==old.colors;
    }
    if (const auto *tile = std::get_if<TileAsset>(&asset)) {
        const auto &old = std::get<TileAsset>(*prior);
        return tile->viewport.width==old.viewport.width && tile->viewport.height==old.viewport.height && tile->colors==old.colors;
    }
    if (const auto *reference = std::get_if<ReferenceAsset>(&asset)) {
        const auto &old = std::get<ReferenceAsset>(*prior);
        return reference->viewport.width==old.viewport.width && reference->viewport.height==old.viewport.height && reference->colors==old.colors;
    }
    if (const auto *ipAdapter = std::get_if<IpAdapterAsset>(&asset)) {
        return *ipAdapter==std::get<IpAdapterAsset>(*prior);
    }
    if (const auto *depth = std::get_if<DepthAsset>(&asset)) {
        const auto &old = std::get<DepthAsset>(*prior);
        return depth->viewport.width==old.viewport.width && depth->viewport.height==old.viewport.height && depth->values==old.values;
    }
    if (const auto *pose = std::get_if<PoseAsset>(&asset)) {
        const auto &old = std::get<PoseAsset>(*prior);
        return pose->viewport.width==old.viewport.width && pose->viewport.height==old.viewport.height && pose->people==old.people;
    }
    if (const auto *raster = std::get_if<RasterAsset>(&asset)) {
        const auto &old=std::get<RasterAsset>(*prior);
        return sameScene3D(*raster,old) && sameNativeColor(*raster,old) && sameNativeMask(*raster,old) && sameTextSource(*raster,old) &&
            sameRasterPixels(raster->pixels,old.pixels);
    }
    if (const auto *video = std::get_if<VideoAsset>(&asset)) {
        const auto &priorVideo = std::get<VideoAsset>(*prior);
        return video->frameRate.numerator == priorVideo.frameRate.numerator
            && video->frameRate.denominator == priorVideo.frameRate.denominator
            && video->frames.size() == priorVideo.frames.size()
            && std::equal(video->frames.begin(), video->frames.end(), priorVideo.frames.begin(), sameRasterPixels);
    }
    if (const auto *chunked = std::get_if<ChunkedRasterAsset>(&asset)) {
        const auto &priorChunks = std::get<ChunkedRasterAsset>(*prior).chunks;
        return chunked->chunks.size() == priorChunks.size()
            && std::equal(chunked->chunks.begin(), chunked->chunks.end(),
                          priorChunks.begin(), [](const RasterChunk &left, const RasterChunk &right) {
                return left.column == right.column && left.row == right.row
                    && sameRasterPixels(left.pixels, right.pixels);
            });
    }
    return false;
}

void writeDocumentHeader(ByteWriter &writer, const Document &document, bool workingRecord,
                         std::optional<CanvasRegion> canvas = {})
{
    if (workingRecord) {
        writer.writeU16(document.formatVersion.major);
        writer.writeU16(document.formatVersion.minor);
        writer.writeI32(document.infiniteCanvas.chunkSize);
    }
    const auto region = canvas.value_or(canvasRegion(document));
    writer.writeI32(region.extent.width);
    writer.writeI32(region.extent.height);
    if (document.formatVersion.minor >= 1) {
        writer.writeU8(document.canvasMode == CanvasMode::Infinite ? 1U : 0U);
        if (document.canvasMode == CanvasMode::Infinite) {
            writer.writeI32(region.origin.x);
            writer.writeI32(region.origin.y);
            writer.writeI32(document.infiniteCanvas.chunkSize);
        }
    }
    writer.writeU32(document.timeline.frameRate.numerator);
    writer.writeU32(document.timeline.frameRate.denominator);
    writer.writeU32(document.timeline.frameCount);
    if (document.formatVersion.minor>=27) {
        writer.writeU32(document.pixelAspectRatio.numerator);
        writer.writeU32(document.pixelAspectRatio.denominator);
    }
    if (document.formatVersion.minor>=33) {
        writer.writeU8(document.pixelsPerInch ? 1 : 0);
        if (document.pixelsPerInch) writer.writeDouble(*document.pixelsPerInch);
    }
    if (document.formatVersion.minor>=38) {
        writer.writeU8(document.measurementScale ? 1 : 0);
        if (document.measurementScale) {
            writer.writeDouble(document.measurementScale->pixelLength);
            writer.writeDouble(document.measurementScale->logicalLength);
            writer.writeString(document.measurementScale->logicalUnit);
        }
    }
    if (document.formatVersion.minor>=39) {
        writer.writeU8(document.workPathAssetId ? 1 : 0);
        if (document.workPathAssetId) {
            writer.writeString(*document.workPathAssetId);
            writer.writeI32(document.workPathOrigin.x);writer.writeI32(document.workPathOrigin.y);
            const auto &t=document.workPathTransform;
            writer.writeDouble(t.m11);writer.writeDouble(t.m12);writer.writeDouble(t.m21);
            writer.writeDouble(t.m22);writer.writeDouble(t.translationX);writer.writeDouble(t.translationY);
        }
    }
    if (document.formatVersion.minor>=42) {
        writer.writeU8(document.colorEncoding.has_value());
        if (document.colorEncoding) {
            const auto &value=*document.colorEncoding;
            writer.writeU8(static_cast<std::uint8_t>(value.model));
            writer.writeU8(static_cast<std::uint8_t>(value.depth));
            writer.writeU8(static_cast<std::uint8_t>(value.intent));
            writer.writeU8(value.blackPointCompensation);
            for (const auto *profile:{&value.working,&value.preview}) {
                writer.writeString(profile->id);writer.writeU64(profile->bytes.size());writer.writeBytes(profile->bytes);
            }
            if (document.formatVersion.minor>=44) {
                writer.writeU8(static_cast<std::uint8_t>(value.channels.size()));
                for (const auto &ink:value.channels) {
                    writer.writeU8(static_cast<std::uint8_t>(ink.kind));
                    writer.writeString(ink.name);
                    for (const auto component:ink.lab) writer.writeDouble(component);
                    writer.writeU32(static_cast<std::uint32_t>(ink.curve.size()));
                    for (const auto &point:ink.curve) {writer.writeDouble(point.input);writer.writeDouble(point.output);}
                }
            }
        }
    }
    if (document.formatVersion.minor>=48) {
        writer.writeU8(!document.notes.empty());
        if (!document.notes.empty()) {
            writer.writeU32(static_cast<std::uint32_t>(document.notes.size()));
            for (const auto &note : document.notes) {
                writer.writeString(note.id); writer.writeString(note.text); writer.writeString(note.author);
                writer.writeDouble(note.x); writer.writeDouble(note.y);
                writer.writeU8(note.iconArgb.has_value());
                if (note.iconArgb) writer.writeU32(*note.iconArgb);
            }
        }
    }
    if (document.formatVersion.minor>=49) {
        writer.writeU8(!document.countGroups.empty());
        if (!document.countGroups.empty()) {
            writer.writeU32(static_cast<std::uint32_t>(document.countGroups.size()));
            for (const auto &group:document.countGroups) {
                writer.writeString(group.id);writer.writeString(group.name);writer.writeU32(group.colorArgb);
                writer.writeU8(group.markerSize);writer.writeU8(group.labelSize);writer.writeU8(group.visible);
                writer.writeU32(static_cast<std::uint32_t>(group.markers.size()));
                for (const auto &marker:group.markers) {
                    writer.writeString(marker.id);writer.writeDouble(marker.x);writer.writeDouble(marker.y);
                }
            }
        }
    }
    writer.writeU32(static_cast<std::uint32_t>(document.assets.size()));
}

// Version 1.24 stores sparse selection masks and relationship values in a
// single independently replaceable record, after publication metadata.
void writeTiledMask(ByteWriter &writer, const TiledMask &value)
{
    const auto mask=value.snapshot();
    writer.writeI32(mask.domain.origin.x); writer.writeI32(mask.domain.origin.y);
    writer.writeI32(mask.domain.extent.width); writer.writeI32(mask.domain.extent.height);
    writer.writeU8(mask.background); writer.writeU32(static_cast<std::uint32_t>(mask.tiles.size()));
    for (const auto &tile : mask.tiles) {
        writer.writeI32(tile.column); writer.writeI32(tile.row);
        writer.writeU8(tile.dense.empty() ? 0 : 1); writer.writeU8(tile.uniform);
        if (!tile.dense.empty()) writer.writeBytes(tile.dense);
    }
}

void writeSelectionLayerRelations(ByteWriter &writer, const SelectionLayerRelations &value, FormatVersion version)
{
    writer.writeU32(static_cast<std::uint32_t>(value.selections.channels().size()));
    for (const auto &channel : value.selections.channels()) {
        writer.writeString(channel.id); writer.writeString(channel.name);
        writeTiledMask(writer, *channel.mask);
    }
    writer.writeU32(static_cast<std::uint32_t>(value.groups.groups().size()));
    for (const auto &group : value.groups.groups()) {
        writer.writeString(group.id); writer.writeString(group.name); writer.writeString(group.parentId);
        writer.writeU8(static_cast<std::uint8_t>(group.mode)); writer.writeU8(group.visible ? 1 : 0);
        if (version.minor >= 30) {
            writer.writeU8(group.mask ? 1 : 0);
            if (group.mask) {
                writer.writeU8(group.mask->enabled ? 1 : 0); writer.writeU8(group.mask->inverted ? 1 : 0);
                writer.writeDouble(group.mask->density);
                writeTiledMask(writer, *group.mask->coverage);
                if (version.minor >= 45) {
                    const auto &t=group.mask->transform;
                    writer.writeDouble(t.m11);writer.writeDouble(t.m12);
                    writer.writeDouble(t.m21);writer.writeDouble(t.m22);
                    writer.writeDouble(t.translationX);writer.writeDouble(t.translationY);
                }
            }
            writer.writeString(group.emptyAboveLayerId);
        }
        if (version.minor>=41) {
            const auto &g=group.appearance;
            writer.writeU8(g!=LayerGroupAppearance{});
            if (g!=LayerGroupAppearance{}) {
                writer.writeDouble(g.opacity); writer.writeU8(encodedBlendMode(g.blendMode));
                LayerAppearance a; a.fillOpacity=g.fillOpacity; a.blendClippedAsGroup=g.blendClippedAsGroup;
                a.blendIf=g.blendIf; a.styles=g.styles;
                writeLayerAppearance(writer,a,version);
            }
        }
        if (version.minor>=47) {
            writer.writeU8(group.vectorMask.has_value());
            if (group.vectorMask) {
                // Reuse the canonical mask encoding while keeping the new
                // attachment versioned independently from group appearance.
                LayerAppearance descriptor;descriptor.vectorMask=group.vectorMask;
                writeLayerAppearance(writer,descriptor,version);
            }
        }
    }
    writer.writeU32(static_cast<std::uint32_t>(value.groups.memberships().size()));
    for (const auto &item : value.groups.memberships()) { writer.writeString(item.layerId); writer.writeString(item.groupId); }
    writer.writeU32(static_cast<std::uint32_t>(value.links.edges().size()));
    for (const auto &edge : value.links.edges()) { writer.writeString(edge.first); writer.writeString(edge.second); }
    for (const auto *entries : {&value.locks.layers(),&value.locks.groups()}) {
        writer.writeU32(static_cast<std::uint32_t>(entries->size()));
        for (const auto &entry : *entries) { writer.writeString(entry.id); writer.writeU8(static_cast<std::uint8_t>(entry.flags)); }
    }
    if (version.minor >= 32) {
        writer.writeU32(static_cast<std::uint32_t>(value.slices.size()));
        for (const auto &slice : value.slices) { writer.writeString(slice.id); writer.writeString(slice.layerId); }
    }
    if (version.minor >= 35) {
        writer.writeU32(static_cast<std::uint32_t>(value.guides.size()));
        for (const auto &guide:value.guides) {
            writer.writeString(guide.id);writer.writeU8(static_cast<std::uint8_t>(guide.orientation));
            writer.writeDouble(guide.position);writer.writeString(guide.artboardId);
        }
    }
}

// Encode one asset using the same canonical representation as a document.
// History can retain only changed assets, rather than a complete document dump.
void writeAsset(ByteWriter &writer,const Asset &asset,FormatVersion version,
                bool compress,bool separateRasters)
{
    const std::uint8_t kind = std::holds_alternative<FillLayerContent>(asset) ? 16U :
        std::holds_alternative<AdjustmentLayerContent>(asset) ? 17U :
        std::holds_alternative<LinkedCanvasAsset>(asset) ? 15U : std::holds_alternative<RasterAsset>(asset)
        ? 0U
        : (std::holds_alternative<VectorAsset>(asset) ? 1U
            : (std::holds_alternative<ChunkedRasterAsset>(asset) ? 2U : (std::holds_alternative<VideoAsset>(asset) ? 3U : (std::holds_alternative<PoseAsset>(asset) ? 4U : (std::holds_alternative<DepthAsset>(asset) ? 5U : (std::holds_alternative<LineArtAsset>(asset) ? 6U : (std::holds_alternative<CannyAsset>(asset) ? 7U : (std::holds_alternative<ScribbleAsset>(asset) ? 8U : (std::holds_alternative<MlsdAsset>(asset) ? 9U : (std::holds_alternative<NormalMapAsset>(asset) ? 10U : (std::holds_alternative<ShuffleAsset>(asset) ? 11U : (std::holds_alternative<TileAsset>(asset) ? 12U : (std::holds_alternative<ReferenceAsset>(asset) ? 13U : 14U)))))))))))));
    writer.writeU8(kind);
    writer.writeString(assetId(asset));
    if (const auto *fill = std::get_if<FillLayerContent>(&asset)) {
        writer.writeI32(fill->extent.width); writer.writeI32(fill->extent.height);
        writer.writeU8(static_cast<std::uint8_t>(fill->kind)); writer.writeU32(fill->color);
        writePoint(writer,fill->start); writePoint(writer,fill->end);
        writer.writeU8(static_cast<std::uint8_t>(fill->spread));
        writer.writeU32(static_cast<std::uint32_t>(fill->stops.size()));
        for (const auto &stop:fill->stops) { writer.writeDouble(stop.position); writer.writeU32(stop.argb); }
        writer.writeString(fill->patternAssetId); writePoint(writer,fill->patternOrigin);
    } else if (const auto *adjustment = std::get_if<AdjustmentLayerContent>(&asset)) {
        writer.writeI32(adjustment->extent.width); writer.writeI32(adjustment->extent.height);
        detail::visitColorAdjustmentFields(adjustment->adjustment,[&](const auto &value) {
            using T=std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<T,double>) writer.writeDouble(value);
            else if constexpr (std::is_same_v<T,bool>) writer.writeU8(value);
            else writer.writeI32(value);
        });
    } else if (const auto *linked = std::get_if<LinkedCanvasAsset>(&asset)) {
        writer.writeU32(linked->frame); writer.writeU64(linked->document.size()); writer.writeBytes(linked->document);
    } else if (const auto *raster = std::get_if<RasterAsset>(&asset)) {
        writeRaster(writer, raster->pixels, compress, separateRasters);
        if (version.minor>=34) {
            writer.writeU8(raster->scene3D ? 1 : 0);
            if (raster->scene3D) {writer.writeU64(raster->scene3D->size());writer.writeBytes(*raster->scene3D);}
        }
        if (version.minor>=42) {
            writer.writeU8(bool(raster->nativeColor));
            if (raster->nativeColor) {
                const auto &color=*raster->nativeColor;
                writer.writeU8(color.alpha);writer.writeU64(color.samples.size());writer.writeBytes(color.samples);
                writer.writeU64(color.preview.size());for (const auto pixel:color.preview) writer.writeU32(pixel);
            }
        }
        if (version.minor>=43) {
            writer.writeU8(bool(raster->nativeMask));
            if (raster->nativeMask) {
                const auto &mask=*raster->nativeMask;
                writer.writeU8(static_cast<std::uint8_t>(mask.depth));
                writer.writeU64(mask.samples.size());writer.writeBytes(mask.samples);
                writer.writeU64(mask.preview.size());for (const auto pixel:mask.preview) writer.writeU32(pixel);
            }
        }
        if (version.minor>=50) {
            writer.writeU8(bool(raster->textSource));
            if (raster->textSource) {
                writer.writeString(raster->textSource->text);writer.writeString(raster->textSource->fontFamily);
                writer.writeDouble(raster->textSource->fontSize);writer.writeU32(raster->textSource->argb);
            }
        }
    } else if (const auto *mlsd = std::get_if<MlsdAsset>(&asset)) {
        writer.writeI32(mlsd->viewport.width); writer.writeI32(mlsd->viewport.height);
        writer.writeU32(static_cast<std::uint32_t>(mlsd->segments.size()));
        for (const auto &line:mlsd->segments) {
            writer.writeString(line.id); writer.writeDouble(line.x1); writer.writeDouble(line.y1);
            writer.writeDouble(line.x2); writer.writeDouble(line.y2); writer.writeDouble(line.confidence);
            writer.writeU8(line.enabled?1:0);
        }
    } else if (const auto *canny = std::get_if<CannyAsset>(&asset)) {
        writer.writeI32(canny->viewport.width); writer.writeI32(canny->viewport.height);
        writer.writeU64(canny->mask.size());
        for (std::uint8_t value : canny->mask) writer.writeU8(value);
    } else if (const auto *scribble = std::get_if<ScribbleAsset>(&asset)) {
        writer.writeI32(scribble->viewport.width); writer.writeI32(scribble->viewport.height);
        writer.writeU64(scribble->mask.size());
        for (std::uint8_t value : scribble->mask) writer.writeU8(value);
    } else if (const auto *lineArt = std::get_if<LineArtAsset>(&asset)) {
        writer.writeI32(lineArt->viewport.width); writer.writeI32(lineArt->viewport.height);
        writer.writeU64(lineArt->coverage.size());
        for (double value : lineArt->coverage) writer.writeDouble(value);
    } else if (const auto *normalMap = std::get_if<NormalMapAsset>(&asset)) {
        writer.writeI32(normalMap->viewport.width); writer.writeI32(normalMap->viewport.height);
        writer.writeU64(normalMap->samples.size());
        for (const auto &sample : normalMap->samples) {
            writer.writeDouble(sample.x); writer.writeDouble(sample.y); writer.writeDouble(sample.z);
            writer.writeU8(sample.valid ? 1 : 0);
        }
    } else if (const auto *shuffle = std::get_if<ShuffleAsset>(&asset)) {
        writer.writeI32(shuffle->viewport.width); writer.writeI32(shuffle->viewport.height);
        writer.writeU64(shuffle->colors.size());
        for (const auto &sample : shuffle->colors) {
            writer.writeU8(sample.red); writer.writeU8(sample.green); writer.writeU8(sample.blue);
        }
    } else if (const auto *tile = std::get_if<TileAsset>(&asset)) {
        writer.writeI32(tile->viewport.width); writer.writeI32(tile->viewport.height);
        writer.writeU64(tile->colors.size());
        for (const auto &sample : tile->colors) {
            writer.writeU8(sample.red); writer.writeU8(sample.green); writer.writeU8(sample.blue);
        }
    } else if (const auto *reference = std::get_if<ReferenceAsset>(&asset)) {
        writer.writeI32(reference->viewport.width); writer.writeI32(reference->viewport.height);
        writer.writeU64(reference->colors.size());
        for (const auto &sample : reference->colors) {
            writer.writeU8(sample.red); writer.writeU8(sample.green); writer.writeU8(sample.blue);
        }
    } else if (const auto *ipAdapter = std::get_if<IpAdapterAsset>(&asset)) {
        const auto &d=ipAdapter->descriptor;
        writer.writeU8(static_cast<std::uint8_t>(d.stage));
        for (const auto *text:{&d.encoderId,&d.encoderRevision,&d.adapterId,&d.adapterRevision,&d.baseModelId,&d.preprocessingId}) writer.writeString(*text);
        const auto writeTensor=[&](const IpAdapterTensor &tensor) {
            writer.writeU32(tensor.tokenCount); writer.writeU32(tensor.channelCount);
            writer.writeU64(tensor.values.size());
            static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
            for (float value:tensor.values) writer.writeU32(std::bit_cast<std::uint32_t>(value));
        };
        writeTensor(ipAdapter->conditional); writer.writeU8(ipAdapter->unconditional?1:0);
        if (ipAdapter->unconditional) writeTensor(*ipAdapter->unconditional);
    } else if (const auto *depth = std::get_if<DepthAsset>(&asset)) {
        writer.writeI32(depth->viewport.width); writer.writeI32(depth->viewport.height);
        writer.writeU64(depth->values.size());
        for (double value : depth->values) writer.writeDouble(value);
    } else if (const auto *pose = std::get_if<PoseAsset>(&asset)) {
        writePoseAsset(writer,*pose);
    } else if (const auto *vector = std::get_if<VectorAsset>(&asset)) {
        writeVector(writer, *vector, version);
    } else if (const auto *video = std::get_if<VideoAsset>(&asset)) {
        writer.writeU32(video->frameRate.numerator);
        writer.writeU32(video->frameRate.denominator);
        writer.writeU32(static_cast<std::uint32_t>(video->frames.size()));
        for (const auto &frame : video->frames) { writeRaster(writer, frame, compress); }
    } else {
        writeChunkedRaster(writer, std::get<ChunkedRasterAsset>(asset), compress, separateRasters);
    }
}

void writePayload(ByteWriter &writer, const Document &document,
                  std::vector<detail::DocumentRecord> *records = nullptr,
                  const Document *previous = nullptr, bool separateRasters = false,
                  std::string_view forceAsset = {},
                  const std::set<std::string_view> *rasterEdits = nullptr,
                  bool portableRecords = false,
                  const SerializationLimits &limits = {},
                  const FormatVersion *previousFormat = nullptr)
{
    const auto record = [&](detail::RecordKind kind, std::string id = {},
                            std::uint32_t position = 0) {
        if (records) {
            records->push_back({kind, std::move(id), position, writer.takeBytes()});
        }
    };
    writeDocumentHeader(writer, document, records != nullptr);
    record(detail::RecordKind::Header);
    // A metadata transaction can borrow the current document as its previous
    // value while carrying the pre-edit model version separately.
    const auto *priorFormat = previousFormat ? previousFormat
        : (previous ? &previous->formatVersion : nullptr);
    std::uint32_t assetPosition = 0;
    for (const Asset &asset : document.assets) {
        const bool requiresSceneTag=priorFormat &&
            (priorFormat->minor>=34)!=(document.formatVersion.minor>=34) &&
            std::holds_alternative<RasterAsset>(asset);
        const bool requiresNativeColorTag=priorFormat &&
            (priorFormat->minor>=42)!=(document.formatVersion.minor>=42) &&
            std::holds_alternative<RasterAsset>(asset);
        const bool requiresNativeMaskTag=priorFormat &&
            (priorFormat->minor>=43)!=(document.formatVersion.minor>=43) &&
            std::holds_alternative<RasterAsset>(asset);
        // Every 1.50 raster record has a text-presence byte, even when no
        // text is present. A version transition must rewrite older records.
        const bool requiresTextTag=priorFormat &&
            (priorFormat->minor>=50)!=(document.formatVersion.minor>=50) &&
            std::holds_alternative<RasterAsset>(asset);
        if (records && !requiresSceneTag && !requiresNativeColorTag && !requiresNativeMaskTag && !requiresTextTag &&
            ((rasterEdits && rasterEdits->contains(assetId(asset))) ||
             (assetId(asset) != forceAsset && unchangedAsset(asset, previous)))) {
            records->push_back({detail::RecordKind::Asset, assetId(asset), assetPosition++, std::nullopt});
            continue;
        }
        writeAsset(writer,asset,document.formatVersion,portableRecords || !records,separateRasters);
        record(detail::RecordKind::Asset, assetId(asset), assetPosition++);
    }

    using ProjectedKeyframe = std::pair<FrameIndex, const Keyframe *>;
    std::vector<std::vector<ProjectedKeyframe>> keyframesByLayer(
        document.layers.size());
    std::unordered_map<std::string_view, std::size_t> layerIndices;
    layerIndices.reserve(document.layers.size());
    for (std::size_t index = 0; index < document.layers.size(); ++index) {
        if ((keyframedLayerSource(document.layers[index]) != nullptr)) {
            layerIndices.emplace(layerProperties(document.layers[index]).id, index);
        }
    }
    for (const Frame &frame : document.frames) {
        for (const Keyframe &keyframe : frame.keyframes) {
            const auto layer = layerIndices.find(keyframe.layerId);
            if (layer != layerIndices.end()) {
                keyframesByLayer[layer->second].emplace_back(frame.index,
                                                             &keyframe);
            }
        }
    }

    writer.writeU32(static_cast<std::uint32_t>(document.layers.size()));
    record(detail::RecordKind::LayerCount);
    for (std::size_t layerIndex = 0;
         layerIndex < document.layers.size();
         ++layerIndex) {
        const Layer &layer = document.layers[layerIndex];
        const LayerProperties &properties = layerProperties(layer);
        writer.writeString(properties.id);
        writer.writeString(properties.name);
        writer.writeU8(properties.visible ? 1U : 0U);
        writer.writeDouble(properties.opacity);
        writer.writeDouble(properties.transform.m11);
        writer.writeDouble(properties.transform.m12);
        writer.writeDouble(properties.transform.m21);
        writer.writeDouble(properties.transform.m22);
        writer.writeDouble(properties.transform.translationX);
        writer.writeDouble(properties.transform.translationY);
        writer.writeU8(encodedBlendMode(properties.blendMode));
        if (document.formatVersion.minor >= 18) {
            writer.writeU8(properties.artboardId ? 1U : 0U);
            if (properties.artboardId) writer.writeString(*properties.artboardId);
        }
        if (document.formatVersion.minor >= 19) {
            const auto kind = layerKind(layer);
            writer.writeU8(kind ? static_cast<std::uint8_t>(*kind) : 255U);
        }
        if (document.formatVersion.minor >= 20) writeLayerAppearance(writer, properties.appearance, document.formatVersion);
        if (const auto *source = staticLayerSource(layer)) {
            writer.writeU8(0);
            writer.writeString(source->assetId);
        } else {
            const auto &keyframes = keyframesByLayer[layerIndex];
            writer.writeU8(1);
            writer.writeU8(contentKind(layer) == ContentKind::Raster ? 0U : (contentKind(layer) == ContentKind::Pose ? 2U : (contentKind(layer) == ContentKind::Depth ? 3U : (contentKind(layer) == ContentKind::LineArt ? 4U : (contentKind(layer) == ContentKind::Canny ? 5U : (contentKind(layer) == ContentKind::Scribble ? 6U : (contentKind(layer) == ContentKind::Mlsd ? 7U : (contentKind(layer) == ContentKind::NormalMap ? 8U : (contentKind(layer) == ContentKind::Shuffle ? 9U : (contentKind(layer) == ContentKind::Tile ? 10U : (contentKind(layer) == ContentKind::Reference ? 11U : (contentKind(layer) == ContentKind::IpAdapter ? 12U : 1U))))))))))));
            writer.writeU32(static_cast<std::uint32_t>(keyframes.size()));
            for (const auto &[frame, keyframe] : keyframes) {
                writer.writeU32(frame);
                writer.writeString(keyframe->assetId);
            }
        }
        if (document.formatVersion.minor >= 3) {
            writer.writeU8(properties.frameRange ? 1U : 0U);
            if (properties.frameRange) {
                writer.writeU32(properties.frameRange->firstFrame);
                writer.writeU32(properties.frameRange->lastFrame);
            }
        }
        if (document.formatVersion.minor >= 7) {
            const auto *semantic = std::get_if<SemanticSegmentLayer>(&layer);
            const auto *pose = std::get_if<PoseLayer>(&layer);
            const auto *depth = std::get_if<DepthLayer>(&layer);
            const auto *lineArt = std::get_if<LineArtLayer>(&layer);
            const auto *canny = std::get_if<CannyLayer>(&layer);
            const auto *scribble = std::get_if<ScribbleLayer>(&layer);
            const auto *normalMap = std::get_if<NormalMapLayer>(&layer);
            const auto *shuffle = std::get_if<ShuffleLayer>(&layer);
            const auto *tile = std::get_if<TileLayer>(&layer);
            const auto *ipAdapter = std::get_if<IpAdapterLayer>(&layer);
            const auto *reference = std::get_if<ReferenceLayer>(&layer);
            const auto *mlsd = std::get_if<MlsdLayer>(&layer);
            writer.writeU8(semantic ? 1U : (pose ? 2U : (depth ? 3U : (lineArt ? 4U : (canny ? 5U : (scribble ? 6U : (mlsd ? 7U : (normalMap ? 8U : (shuffle ? 9U : (tile ? 10U : (reference ? 11U : (ipAdapter ? 12U : 0U))))))))))));
            if (semantic) { writeSemanticSegment(writer, *semantic); }
            if (pose || depth || lineArt || canny || scribble || mlsd || normalMap || shuffle || tile || reference || ipAdapter) {
                const auto &c=pose ? pose->control : (depth ? depth->control : (lineArt ? lineArt->control : (canny ? canny->control : (scribble ? scribble->control : (mlsd ? mlsd->control : (normalMap ? normalMap->control : (shuffle ? shuffle->control : (tile ? tile->control : (reference ? reference->control : ipAdapter->control))))))))); writer.writeU8(c.enabled?1:0); writer.writeString(c.modelId); writer.writeString(c.modelRevision);
                writer.writeDouble(c.conditioningScale); writer.writeDouble(c.guidanceStart); writer.writeDouble(c.guidanceEnd);
            }
            if (reference) {
                writer.writeU8(static_cast<std::uint8_t>(reference->reference.mode));
                writer.writeDouble(reference->reference.styleFidelity);
            }
        }
        if (document.formatVersion.minor >= 6) {
            writer.writeU32(static_cast<std::uint32_t>(properties.motion.size()));
            for (const auto &key : properties.motion) {
                writer.writeU32(key.frame);
                writePoint(writer, key.value.position);
                writePoint(writer, key.value.scale);
                writePoint(writer, key.value.anchor);
                writer.writeDouble(key.value.rotationDegrees);
                writer.writeDouble(key.value.opacity);
                writer.writeU8(static_cast<std::uint8_t>(key.interpolation));
            }
            if (const auto *video = std::get_if<VideoLayer>(&layer)) {
                writer.writeU32(video->playback.sourceInFrame);
                writeOptionalU32(writer, video->playback.sourceOutFrame);
                writer.writeU8(static_cast<std::uint8_t>(video->playback.endBehavior));
                if (document.formatVersion.minor>=31) {
                    writer.writeU32(static_cast<std::uint32_t>(video->playback.frameMap.size()));
                    for (const auto &entry : video->playback.frameMap) writeOptionalU32(writer,entry);
                }
                if (document.formatVersion.minor>=36) {
                    writer.writeU32(static_cast<std::uint32_t>(video->playback.editedFrames.size()));
                    for (const auto &entry:video->playback.editedFrames) {
                        writer.writeU32(entry.offset);writer.writeString(entry.assetId);
                    }
                }
            }
        }
        if (document.formatVersion.minor>=37)
            if (const auto *video=std::get_if<DynamicBitmapLayer>(&layer)) {
                writer.writeU32(static_cast<std::uint32_t>(video->originalFrames.size()));
                for (const auto &entry:video->originalFrames) {
                    writer.writeU32(entry.offset);writer.writeString(entry.assetId);
                }
            }
        if (document.formatVersion.minor>=40)
            if (const auto *video=std::get_if<DynamicBitmapLayer>(&layer)) {
                writer.writeU8(video->sourceFootage ? 1 : 0);
                if (video->sourceFootage) {
                    writer.writeU32(video->sourceFootage->frameRate.numerator);
                    writer.writeU32(video->sourceFootage->frameRate.denominator);
                    writer.writeU32(static_cast<std::uint32_t>(video->sourceFootage->frames.size()));
                    for (const auto &id:video->sourceFootage->frames) writer.writeString(id);
                }
            }
        record(detail::RecordKind::Layer, properties.id, static_cast<std::uint32_t>(layerIndex));
    }
    if (document.formatVersion.minor >= 2) {
        writer.writeU8(document.stableDiffusionMetadata ? 1U : 0U);
        if (document.stableDiffusionMetadata) {
            writeStableDiffusionMetadata(writer,
                                         *document.stableDiffusionMetadata);
        }
    }
    record(detail::RecordKind::Metadata);
    if (document.formatVersion.minor >= 4) {
        writer.writeU32(static_cast<std::uint32_t>(document.audioAssets.size()));
        record(detail::RecordKind::AudioAssetCount);
        for (std::size_t index = 0; index < document.audioAssets.size(); ++index) {
            const AudioAsset &asset = document.audioAssets[index];
            const AudioAsset *prior = previous ? findAudioAsset(*previous, asset.id) : nullptr;
            // The live document is also used as the previous value for
            // metadata-only file transactions. Identity proves the audio
            // payload unchanged without scanning every PCM sample.
            if (records && prior && (prior == &asset || *prior == asset)) {
                records->push_back({detail::RecordKind::AudioAsset, asset.id,
                                   static_cast<std::uint32_t>(index), std::nullopt});
                continue;
            }
            writer.writeString(asset.id);
            writer.writeU32(asset.sampleRate);
            writer.writeU16(asset.channelCount);
            writer.writeU64(asset.samples.size());
            for (const std::int16_t sample : asset.samples) {
                writer.writeU16(std::bit_cast<std::uint16_t>(sample));
            }
            record(detail::RecordKind::AudioAsset, asset.id,
                   static_cast<std::uint32_t>(index));
        }
        writer.writeU32(static_cast<std::uint32_t>(document.audioTracks.size()));
        record(detail::RecordKind::AudioTrackCount);
        for (std::size_t index = 0; index < document.audioTracks.size(); ++index) {
            const AudioTrackLayer &track = document.audioTracks[index];
            writer.writeString(track.id);
            writer.writeString(track.name);
            writer.writeU8(track.muted ? 1U : 0U);
            writer.writeDouble(track.gainDb);
            writer.writeU32(static_cast<std::uint32_t>(track.clips.size()));
            for (const AudioClip &clip : track.clips) {
                writer.writeString(clip.id);
                writer.writeString(clip.name);
                writer.writeString(clip.assetId);
                writer.writeU32(clip.startFrame);
                writer.writeU32(clip.durationFrames);
                writer.writeU64(clip.sourceOffsetSamples);
                writer.writeDouble(clip.gainDb);
                writer.writeU8(clip.enabled ? 1U : 0U);
            }
            record(detail::RecordKind::AudioTrack, track.id,
                   static_cast<std::uint32_t>(index));
        }
    }
    if (document.formatVersion.minor >= 5) {
        writer.writeString(authorshipDump(document.authorship));
        record(detail::RecordKind::Authorship);
    }
    if (document.formatVersion.minor >= 18) {
        writer.writeU32(static_cast<std::uint32_t>(document.artboards.size()));
        record(detail::RecordKind::ArtboardCount);
        for (std::size_t index = 0; index < document.artboards.size(); ++index) {
            const auto &a = document.artboards[index];
            writer.writeString(a.id); writer.writeString(a.name);
            writer.writeI32(a.region.origin.x); writer.writeI32(a.region.origin.y);
            writer.writeI32(a.region.extent.width); writer.writeI32(a.region.extent.height);
            writer.writeU32(a.backgroundArgb); writer.writeU8(a.visible ? 1U : 0U);
            if (document.formatVersion.minor >= 27) {
                writer.writeU8(a.geometry ? 1U : 0U);
                if (a.geometry) {
                    writer.writeI32(a.geometry->extent.width); writer.writeI32(a.geometry->extent.height);
                    const auto &t=a.geometry->transform;
                    writer.writeDouble(t.m11); writer.writeDouble(t.m12); writer.writeDouble(t.m21);
                    writer.writeDouble(t.m22); writer.writeDouble(t.translationX); writer.writeDouble(t.translationY);
                }
            }
            record(detail::RecordKind::Artboard, a.id, static_cast<std::uint32_t>(index));
        }
    }
    if (document.formatVersion.minor >= 22) {
        writer.writeU8(document.publicationMetadata ? 1U : 0U);
        if (document.publicationMetadata) {
            const auto &m = *document.publicationMetadata;
            writer.writeString(m.title); writer.writeString(m.description); writer.writeString(m.coverArtboardId);
            writer.writeU32(static_cast<std::uint32_t>(m.canvases.size()));
            for (const auto &canvas : m.canvases) {
                writer.writeString(canvas.artboardId); writer.writeString(canvas.caption); writer.writeString(canvas.alternativeText);
            }
            writer.writeU32(static_cast<std::uint32_t>(m.settings.size()));
            for (const auto &[key,value] : m.settings) {
                writer.writeString(key);
                writer.writeU8(std::holds_alternative<std::string>(value) ? 0U : 1U);
                if (const auto *s=std::get_if<std::string>(&value)) writer.writeString(*s);
                else writer.writeU8(std::get<bool>(value) ? 1U : 0U);
            }
        }
        record(detail::RecordKind::PublicationMetadata);
    }
    if (document.formatVersion.minor >= 24) {
        writeSelectionLayerRelations(writer, document.relations, document.formatVersion);
        record(detail::RecordKind::SelectionLayerRelations);
    }
    if (document.formatVersion.minor >= 28) {
        writer.writeU8(document.sequenceProject ? 1U : 0U);
        if (document.sequenceProject) {
            auto encoded = detail::encodeTimelineProject(*document.sequenceProject, limits);
            if (encoded.error.code != IiscErrorCode::None)
                throw DecodeFailure(encoded.error.code, encoded.error.offset, encoded.error.message);
            writer.writeU64(encoded.bytes.size());
            writer.writeBytes(encoded.bytes);
        }
        record(detail::RecordKind::SequenceProject);
        writer.writeU32(static_cast<std::uint32_t>(document.sequenceMedia.size()));
        record(detail::RecordKind::SequenceMediaCount);
        for (std::size_t i = 0; i < document.sequenceMedia.size(); ++i) {
            const auto &media = document.sequenceMedia[i];
            const auto unchanged = previous && std::any_of(previous->sequenceMedia.begin(), previous->sequenceMedia.end(),
                [&](const TimelineOwnedMedia &prior) { return prior == media; });
            if (records && unchanged) {
                records->push_back({detail::RecordKind::SequenceMedia, media.id, static_cast<std::uint32_t>(i), std::nullopt});
                continue;
            }
            writer.writeString(media.id);
            writer.writeString(media.mediaType);
            writer.writeU64(media.bytes->size());
            writer.writeBytes(*media.bytes);
            record(detail::RecordKind::SequenceMedia, media.id, static_cast<std::uint32_t>(i));
        }
    }
}

class DocumentReader final {
    struct PendingKeyframe {
        FrameIndex frame = 0;
        std::size_t layerIndex = 0;
        std::string assetId;
    };

public:
    DocumentReader(ByteReader &reader, const SerializationLimits &limits,
                   bool workingFile = false,
                   const detail::WorkingRasterReader *rasterReader = nullptr)
        : m_reader(reader),
          m_limits(limits),
          m_workingFile(workingFile), m_rasterReader(rasterReader)
    {
    }

    Document read(FormatVersion version)
    {
        Document document;
        readHeader(document, version);

        const std::uint32_t assetCount = limitedCount(m_limits.maximumAssets, "asset");
        // Every supported asset needs a tag, an identifier-length field and
        // at least one four-byte payload field (the smallest is an empty
        // chunked-raster count). A checksummed container claiming more assets
        // than can physically fit is structurally invalid; reject it before
        // reserving memory or interpreting following layer bytes as assets.
        constexpr std::uint64_t minimumAssetBytes = 1 + 4 + 4;
        if (assetCount > m_reader.remaining() / minimumAssetBytes)
            m_reader.fail(IiscErrorCode::InvalidData, "asset count cannot fit in the payload");
        document.assets.reserve(assetCount);
        for (std::uint32_t index = 0; index < assetCount; ++index) {
            document.assets.push_back(readAsset(version));
        }

        const std::uint32_t layerCount = limitedCount(m_limits.maximumLayers, "layer");
        document.layers.reserve(layerCount);
        for (std::uint32_t index = 0; index < layerCount; ++index) {
            document.layers.push_back(readLayer(document, index, version));
        }
        std::sort(m_pendingKeyframes.begin(), m_pendingKeyframes.end(),
                  [&document](const PendingKeyframe &left,
                              const PendingKeyframe &right) {
                      if (left.frame != right.frame) {
                          return left.frame < right.frame;
                      }
                      return layerProperties(document.layers[left.layerIndex]).id
                          < layerProperties(document.layers[right.layerIndex]).id;
                  });
        std::size_t ownedFrameCount = 0;
        std::optional<FrameIndex> priorFrame;
        for (const PendingKeyframe &pending : m_pendingKeyframes) {
            if (!priorFrame || *priorFrame != pending.frame) {
                ++ownedFrameCount;
                priorFrame = pending.frame;
            }
        }
        if (ownedFrameCount > m_limits.maximumFrames) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          "owned frame count exceeds the configured limit");
        }
        document.frames.reserve(ownedFrameCount);
        for (PendingKeyframe &pending : m_pendingKeyframes) {
            if (document.frames.empty()
                || document.frames.back().index != pending.frame) {
                document.frames.push_back(Frame{pending.frame, {}});
            }
            document.frames.back().keyframes.push_back({
                layerProperties(document.layers[pending.layerIndex]).id,
                std::move(pending.assetId),
            });
        }
        std::vector<PendingKeyframe>().swap(m_pendingKeyframes);
        if (version.minor >= 2 && readBoolean()) {
            document.stableDiffusionMetadata = readStableDiffusionMetadata();
        }
        if (version.minor >= 4) {
            readAudio(document);
        }
        if (version.minor >= 5) {
            document.authorship = readAuthorship();
        }
        if (version.minor >= 18) {
            const auto count = limitedCount(m_limits.maximumArtboards, "artboard");
            requireCollectionBytes(count, 29);
            document.artboards.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                document.artboards.push_back(readArtboard(version));
            }
        }
        if (version.minor >= 22 && readBoolean()) {
            document.publicationMetadata = readPublication();
        }
        if (version.minor >= 24) document.relations = readSelectionLayerRelations(version);
        if (version.minor >= 28) {
            document.sequenceProject = readOptionalSequenceProject();
            const auto count = limitedCount(m_limits.maximumTimelineMediaAssets, "sequence media");
            document.sequenceMedia.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) document.sequenceMedia.push_back(readSequenceMedia());
        }
        return document;
    }

    std::optional<TimelineProject> readOptionalSequenceProject()
    {
        if (!readBoolean()) return {};
        const auto size = m_reader.readU64();
        if (size > m_limits.maximumTimelineProjectBytes || size > m_limits.maximumContainerBytes)
            m_reader.fail(IiscErrorCode::LimitExceeded, "sequence project exceeds the configured limit");
        auto decoded = detail::decodeTimelineProject(m_reader.readBytes(size), m_limits);
        if (decoded.error.code != IiscErrorCode::None)
            m_reader.fail(decoded.error.code, decoded.error.message);
        return std::move(decoded.project);
    }

    TimelineOwnedMedia readSequenceMedia()
    {
        TimelineOwnedMedia media;
        media.id = readString();
        media.mediaType = readString();
        const auto size = m_reader.readU64();
        if (size > m_limits.maximumTimelineMediaBytes || size > m_limits.maximumContainerBytes ||
            !addWithin(m_sequenceMediaBytes, size, m_limits.maximumTimelineMediaBytes))
            m_reader.fail(IiscErrorCode::LimitExceeded, "owned sequence media exceed the configured limit");
        const auto bytes = m_reader.readBytes(size);
        media.bytes = std::make_shared<const std::vector<std::uint8_t>>(bytes.begin(), bytes.end());
        return media;
    }

    void readHeader(Document &document, FormatVersion version)
    {
        document.formatVersion = version;
        document.extent = {m_reader.readI32(), m_reader.readI32()};
        if (version.minor >= 1) {
            const std::uint8_t canvasMode = m_reader.readU8();
            if (canvasMode == 1U) {
                document.canvasMode = CanvasMode::Infinite;
                document.infiniteCanvas.origin = {m_reader.readI32(), m_reader.readI32()};
                document.infiniteCanvas.chunkSize = m_reader.readI32();
            } else if (canvasMode != 0U) {
                m_reader.fail(IiscErrorCode::InvalidData, "unknown canvas mode tag");
            }
        }
        document.timeline.frameRate = {m_reader.readU32(), m_reader.readU32()};
        document.timeline.frameCount = m_reader.readU32();
        if (version.minor>=27)
            document.pixelAspectRatio={m_reader.readU32(),m_reader.readU32()};
        if (version.minor>=33) {
            const auto present=m_reader.readU8();
            if (present>1) m_reader.fail(IiscErrorCode::InvalidData,"invalid physical resolution presence tag");
            if (present) document.pixelsPerInch=m_reader.readDouble();
        }
        if (version.minor>=38 && readBoolean())
            document.measurementScale=DocumentMeasurementScale{m_reader.readDouble(),m_reader.readDouble(),readString()};
        if (version.minor>=39 && readBoolean()) {
            document.workPathAssetId=readString();
            document.workPathOrigin={m_reader.readI32(),m_reader.readI32()};
            document.workPathTransform={m_reader.readDouble(),m_reader.readDouble(),m_reader.readDouble(),
                m_reader.readDouble(),m_reader.readDouble(),m_reader.readDouble()};
        }
        if (version.minor>=42 && readBoolean()) {
            DocumentColorEncoding value;
            value.model=static_cast<DocumentColorModel>(m_reader.readU8());
            value.depth=static_cast<DocumentSampleDepth>(m_reader.readU8());
            value.intent=static_cast<DocumentRenderingIntent>(m_reader.readU8());
            value.blackPointCompensation=readBoolean();
            for (auto *profile:{&value.working,&value.preview}) {
                profile->id=readString();const auto size=m_reader.readU64();
                addTotal(m_totals.colorProfileBytes,size,m_limits.maximumColorProfileBytes,"color profile bytes");
                if (size>m_limits.maximumContainerBytes) m_reader.fail(IiscErrorCode::LimitExceeded,"color profile exceeds container limit");
                const auto bytes=m_reader.readBytes(size);profile->bytes.assign(bytes.begin(),bytes.end());
            }
            if (version.minor>=44) {
                const auto count=m_reader.readU8();
                if (count>56) m_reader.fail(IiscErrorCode::LimitExceeded,"spot ink count exceeds its limit");
                value.channels.reserve(count);
                for (unsigned i=0;i<count;++i) {
                    DocumentColorChannel ink;ink.kind=static_cast<DocumentChannelKind>(m_reader.readU8());ink.name=readString();
                    for (auto &component:ink.lab) component=m_reader.readDouble();
                    const auto points=m_reader.readU32();
                    if (points>1024) m_reader.fail(IiscErrorCode::LimitExceeded,"spot ink curve exceeds its limit");
                    ink.curve.reserve(points);
                    for (std::uint32_t p=0;p<points;++p) ink.curve.push_back({m_reader.readDouble(),m_reader.readDouble()});
                    value.channels.push_back(std::move(ink));
                }
            }
            document.colorEncoding=std::move(value);
        }
        if (version.minor>=48 && readBoolean()) {
            const auto count=limitedCount(m_limits.maximumDocumentNotes,"document note");
            if (!count) m_reader.fail(IiscErrorCode::InvalidData,"empty document note collection is noncanonical");
            requireCollectionBytes(count,29);
            document.notes.reserve(count);
            for (std::uint32_t i=0; i<count; ++i) {
                DocumentNote note;
                note.id=readString(); note.text=readString(); note.author=readString();
                note.x=m_reader.readDouble(); note.y=m_reader.readDouble();
                if (readBoolean()) note.iconArgb=m_reader.readU32();
                document.notes.push_back(std::move(note));
            }
        }
        if (version.minor>=49 && readBoolean()) {
            const auto groups=limitedCount(m_limits.maximumDocumentCountGroups,"document count group");
            if (!groups) m_reader.fail(IiscErrorCode::InvalidData,"empty document count collection is noncanonical");
            requireCollectionBytes(groups,19);
            document.countGroups.reserve(groups);std::uint64_t totalMarkers=0;
            for (std::uint32_t i=0;i<groups;++i) {
                DocumentCountGroup group;group.id=readString();group.name=readString();group.colorArgb=m_reader.readU32();
                group.markerSize=m_reader.readU8();group.labelSize=m_reader.readU8();group.visible=readBoolean();
                const auto markers=limitedCount(m_limits.maximumDocumentCountMarkers,"document count marker");
                if (markers>m_limits.maximumDocumentCountMarkers-totalMarkers)
                    m_reader.fail(IiscErrorCode::LimitExceeded,"document count marker count exceeds the configured limit");
                totalMarkers+=markers;requireCollectionBytes(markers,20);group.markers.reserve(markers);
                for (std::uint32_t j=0;j<markers;++j)
                    group.markers.push_back({readString(),m_reader.readDouble(),m_reader.readDouble()});
                document.countGroups.push_back(std::move(group));
            }
        }

        std::uint64_t canvasPixels = 0;
        if (!pixelCountWithin(document.extent.width,
                              document.extent.height,
                              m_limits.maximumCanvasPixels,
                              canvasPixels)) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          "decoded canvas pixel count exceeds the configured limit");
        }
    }

    Asset readAsset(FormatVersion version)
    {
        const std::uint8_t kind = m_reader.readU8();
        // Reject an unknown or version-incompatible tag before consuming its
        // untrusted identifier length. Otherwise malformed data can be reported
        // as a string allocation/truncation error before its tag is checked.
        constexpr std::uint16_t minimumMinor[] = {
            0, 0, 1, 6, 8, 9, 10, 11, 11, 12, 13, 14, 15, 16, 17, 23, 25, 25,
        };
        if (kind >= std::size(minimumMinor) || version.minor < minimumMinor[kind])
            m_reader.fail(IiscErrorCode::InvalidData, "unknown asset kind tag");
        const std::string id = readString();
        if (kind == 16 && version.minor >= 25) {
            FillLayerContent fill; fill.id=id; fill.extent={m_reader.readI32(),m_reader.readI32()};
            fill.kind=static_cast<FillLayerKind>(m_reader.readU8()); fill.color=m_reader.readU32();
            fill.start={m_reader.readDouble(),m_reader.readDouble()}; fill.end={m_reader.readDouble(),m_reader.readDouble()};
            fill.spread=static_cast<FillGradientSpread>(m_reader.readU8());
            const auto count=m_reader.readU32();
            if (count>256) m_reader.fail(IiscErrorCode::LimitExceeded,"fill gradient stop budget exceeded");
            addTotal(m_totals.fillGradientStops,count,m_limits.maximumTotalFillGradientStops,"fill gradient stop");
            requireCollectionBytes(count,12); fill.stops.reserve(count);
            for (std::uint32_t i=0;i<count;++i) fill.stops.push_back({m_reader.readDouble(),m_reader.readU32()});
            fill.patternAssetId=readString(); fill.patternOrigin={m_reader.readDouble(),m_reader.readDouble()};
            return fill;
        } else if (kind == 17 && version.minor >= 25) {
            AdjustmentLayerContent adjustment; adjustment.id=id;
            adjustment.extent={m_reader.readI32(),m_reader.readI32()};
            detail::visitColorAdjustmentFields(adjustment.adjustment,[&](auto &value) {
                using T=std::remove_cvref_t<decltype(value)>;
                if constexpr (std::is_same_v<T,double>) value=m_reader.readDouble();
                else if constexpr (std::is_same_v<T,bool>) value=readBoolean();
                else value=m_reader.readI32();
            });
            return adjustment;
        } else if (kind == 0) {
            RasterAsset asset{id,readRaster(id)};
            if (version.minor>=34 && readBoolean()) {
                const auto size=m_reader.readU64();
                addTotal(m_totals.scene3DBytes,size,m_limits.maximumScene3DBytes,"3D source archive bytes");
                if (size>m_limits.maximumContainerBytes) m_reader.fail(IiscErrorCode::LimitExceeded,"3D source archive exceeds the container limit");
                const auto bytes=m_reader.readBytes(size);
                asset.scene3D=std::make_shared<const std::vector<std::uint8_t>>(bytes.begin(),bytes.end());
            }
            if (version.minor>=42 && readBoolean()) {
                NativeRasterColor color;color.alpha=readBoolean();const auto size=m_reader.readU64();
                addTotal(m_totals.nativeColorBytes,size,m_limits.maximumNativeColorBytes,"native color bytes");
                if (size>m_limits.maximumContainerBytes) m_reader.fail(IiscErrorCode::LimitExceeded,"native color exceeds container limit");
                const auto samples=m_reader.readBytes(size);color.samples.assign(samples.begin(),samples.end());
                const auto count=m_reader.readU64();
                if (count>std::numeric_limits<std::size_t>::max()/sizeof(std::uint32_t) ||
                    count>m_limits.maximumTotalRasterPixels)
                    m_reader.fail(IiscErrorCode::LimitExceeded,"native preview exceeds its pixel budget");
                addTotal(m_totals.nativeColorBytes,count*4,m_limits.maximumNativeColorBytes,"native preview bytes");
                requireCollectionBytes(count,4);color.preview.reserve(static_cast<std::size_t>(count));
                for (std::uint64_t i=0;i<count;++i) color.preview.push_back(m_reader.readU32());
                asset.nativeColor=std::make_shared<const NativeRasterColor>(std::move(color));
            }
            if (version.minor>=43 && readBoolean()) {
                NativeMaskCoverage mask;mask.depth=static_cast<DocumentSampleDepth>(m_reader.readU8());
                const auto size=m_reader.readU64();
                addTotal(m_totals.nativeColorBytes,size,m_limits.maximumNativeColorBytes,"native mask bytes");
                if (size>m_limits.maximumContainerBytes) m_reader.fail(IiscErrorCode::LimitExceeded,"native mask exceeds container limit");
                const auto samples=m_reader.readBytes(size);mask.samples.assign(samples.begin(),samples.end());
                const auto count=m_reader.readU64();
                if (count>std::numeric_limits<std::size_t>::max()/sizeof(std::uint32_t) || count>m_limits.maximumTotalRasterPixels)
                    m_reader.fail(IiscErrorCode::LimitExceeded,"native mask preview exceeds its pixel budget");
                addTotal(m_totals.nativeColorBytes,count*4,m_limits.maximumNativeColorBytes,"native mask preview bytes");
                requireCollectionBytes(count,4);mask.preview.reserve(static_cast<std::size_t>(count));
                for (std::uint64_t i=0;i<count;++i) mask.preview.push_back(m_reader.readU32());
                asset.nativeMask=std::make_shared<const NativeMaskCoverage>(std::move(mask));
            }
            if (version.minor>=50 && readBoolean()) {
                TextRasterSource source;source.text=readString();source.fontFamily=readString();
                source.fontSize=m_reader.readDouble();source.argb=m_reader.readU32();
                asset.textSource=std::make_shared<const TextRasterSource>(std::move(source));
            }
            return asset;
        } else if (kind == 15 && version.minor >= 23) {
            const auto frame = m_reader.readU32();
            const auto size = m_reader.readU64();
            addTotal(m_totals.embeddedCanvasBytes, size, m_limits.maximumEmbeddedCanvasBytes, "embedded canvas bytes");
            if (!m_limits.maximumEmbeddedCanvasDepth) m_reader.fail(IiscErrorCode::LimitExceeded, "embedded canvas depth exceeded");
            const auto bytes = m_reader.readBytes(size);
            return LinkedCanvasAsset{id, {bytes.begin(), bytes.end()}, frame};
        } else if (kind == 1) {
            return readVector(id,version);
        } else if (kind == 2 && version.minor >= 1) {
            return readChunkedRaster(id);
        } else if (kind == 10 && version.minor >= 13) {
            return readNormalMapAsset(id);
        } else if (kind == 11 && version.minor >= 14) {
            return readShuffleAsset(id);
        } else if (kind == 12 && version.minor >= 15) {
            return readTileAsset(id);
        } else if (kind == 14 && version.minor >= 17) {
            return readIpAdapterAsset(id);
        } else if (kind == 13 && version.minor >= 16) {
            return readReferenceAsset(id);
        } else if (kind == 9 && version.minor >= 12) {
            return readMlsdAsset(id);
        } else if (kind == 7 && version.minor >= 11) {
            return readCannyAsset(id);
        } else if (kind == 8 && version.minor >= 11) {
            return readScribbleAsset(id);
        } else if (kind == 6 && version.minor >= 10) {
            return readLineArtAsset(id);
        } else if (kind == 5 && version.minor >= 9) {
            return readDepthAsset(id);
        } else if (kind == 4 && version.minor >= 8) {
            return readPoseAsset(id);
        } else if (kind == 3 && version.minor >= 6) {
            VideoAsset video;
            video.id = id;
            video.frameRate = {m_reader.readU32(), m_reader.readU32()};
            const auto count = m_reader.readU32();
            addTotal(m_totals.videoFrames, count, m_limits.maximumTotalVideoFrames, "video frame");
            requireCollectionBytes(count, 25);
            video.frames.reserve(count);
            for (std::uint32_t frame = 0; frame < count; ++frame) { video.frames.push_back(readRaster()); }
            return std::move(video);
        } else {
            m_reader.fail(IiscErrorCode::InvalidData, "unknown asset kind tag");
        }
    }

    DocumentAuthorship readAuthorship()
    {
        const auto dump = readStringWithLimit(DocumentAuthorship::MaximumBytes, "authorship");
        auto authorship = authorshipFromDump(dump);
        if (!authorship) m_reader.fail(IiscErrorCode::InvalidData, "invalid authorship metadata");
        return std::move(*authorship);
    }

    Artboard readArtboard(FormatVersion version)
    {
        Artboard a;
        a.id = readString(); a.name = readString();
        a.region.origin = {m_reader.readI32(), m_reader.readI32()};
        a.region.extent = {m_reader.readI32(), m_reader.readI32()};
        std::uint64_t pixels = 0;
        if (!pixelCountWithin(a.region.extent.width, a.region.extent.height, m_limits.maximumCanvasPixels, pixels))
            m_reader.fail(IiscErrorCode::LimitExceeded, "artboard extent exceeds the pixel limit");
        a.backgroundArgb = m_reader.readU32(); a.visible = readBoolean();
        if (version.minor >= 27 && readBoolean()) {
            ArtboardGeometry geometry;
            geometry.extent={m_reader.readI32(),m_reader.readI32()};
            auto &t=geometry.transform;
            t.m11=m_reader.readDouble(); t.m12=m_reader.readDouble(); t.m21=m_reader.readDouble();
            t.m22=m_reader.readDouble(); t.translationX=m_reader.readDouble(); t.translationY=m_reader.readDouble();
            a.geometry=geometry;
        }
        return a;
    }

    // Decode bounded sparse masks and reject duplicates, dangling group parents,
    // cycles and malformed tiles before publishing a document.
    // Restore one bounded sparse document-coordinate mask. Selection channels
    // and groups share the same aggregate tile and dense-byte limits.
    std::shared_ptr<const TiledMask> readRelationMask()
    {
        TiledMaskData mask;
        mask.domain.origin={m_reader.readI32(),m_reader.readI32()};
        mask.domain.extent={m_reader.readI32(),m_reader.readI32()};
        mask.background=m_reader.readU8();
        const auto tiles=limitedCount(static_cast<std::uint32_t>(std::min<std::uint64_t>(m_limits.maximumSelectionTiles,UINT32_MAX)),"selection tile");
        addTotal(m_totals.selectionTiles,tiles,m_limits.maximumSelectionTiles,"selection tile");
        requireCollectionBytes(tiles,10); mask.tiles.reserve(tiles);
        for (std::uint32_t t=0;t<tiles;++t) {
            TiledMaskTileData tile; tile.column=m_reader.readI32(); tile.row=m_reader.readI32();
            const bool dense=readBoolean(); tile.uniform=m_reader.readU8();
            if (dense) {
                addTotal(m_totals.selectionDenseBytes,4096,m_limits.maximumSelectionDenseBytes,"selection dense bytes");
                const auto bytes=m_reader.readBytes(4096); tile.dense.assign(bytes.begin(),bytes.end());
            }
            mask.tiles.push_back(std::move(tile));
        }
        auto restored=TiledMask::fromSnapshot(mask,{static_cast<std::size_t>(m_limits.maximumSelectionTiles),
                                                   static_cast<std::size_t>(m_limits.maximumSelectionDenseBytes)});
        if (!restored.ok()) m_reader.fail(IiscErrorCode::InvalidData,"invalid relationship mask");
        return std::make_shared<const TiledMask>(std::move(restored.mask));
    }

    iiSharedCanvas::SelectionLayerRelations readSelectionLayerRelations(FormatVersion version)
    {
        iiSharedCanvas::SelectionLayerRelations value;
        const auto channels=limitedCount(m_limits.maximumSelectionChannels,"selection channel");
        requireCollectionBytes(channels,29);
        for (std::uint32_t i=0;i<channels;++i) {
            auto id=readString(); auto name=readString();
            auto mask=readRelationMask();
            if (!value.selections.insert({std::move(id),std::move(name),std::move(mask)}))
                m_reader.fail(IiscErrorCode::InvalidData,"invalid or duplicate selection channel");
        }
        const auto groups=limitedCount(m_limits.maximumLayerGroups,"layer group"); requireCollectionBytes(groups,14);
        std::vector<std::pair<std::string,std::string>> parents; parents.reserve(groups);
        std::vector<std::pair<std::string,std::string>> anchors; anchors.reserve(groups);
        for (std::uint32_t i=0;i<groups;++i) {
            LayerGroup group; group.id=readString(); group.name=readString();
            auto parent=readString(); const auto mode=m_reader.readU8(); group.visible=readBoolean();
            if (mode>1) m_reader.fail(IiscErrorCode::InvalidData,"invalid group mode");
            if (version.minor >= 30 && readBoolean()) {
                const bool enabled=readBoolean(), inverted=readBoolean();
                const auto density=m_reader.readDouble();
                group.mask=LayerGroupMask{readRelationMask(),enabled,inverted,density};
                if (version.minor >= 45) {
                    auto &t=group.mask->transform;
                    t.m11=m_reader.readDouble();t.m12=m_reader.readDouble();
                    t.m21=m_reader.readDouble();t.m22=m_reader.readDouble();
                    t.translationX=m_reader.readDouble();t.translationY=m_reader.readDouble();
                }
            }
            if (version.minor >= 30) anchors.emplace_back(group.id,readString());
            if (version.minor>=41 && readBoolean()) {
                auto &g=group.appearance;
                g.opacity=m_reader.readDouble();g.blendMode=readBlendMode(version);
                auto a=readLayerAppearance(version);
                if (a.clippedToBelow || a.rasterMask || a.vectorMask || a.filterMask || !a.filters.empty() ||
                    !a.maskStack.empty() || !a.maskStackEnabled)
                    m_reader.fail(IiscErrorCode::InvalidData,"unsupported group appearance attachments");
                g.fillOpacity=a.fillOpacity;g.blendClippedAsGroup=a.blendClippedAsGroup;
                g.blendIf=std::move(a.blendIf);g.styles=std::move(a.styles);
            }
            if (version.minor>=47 && readBoolean()) {
                auto descriptor=readLayerAppearance(version);
                group.vectorMask=std::move(descriptor.vectorMask);
                descriptor.vectorMask.reset();
                if (!group.vectorMask || descriptor!=LayerAppearance{})
                    m_reader.fail(IiscErrorCode::InvalidData,"invalid group vector mask descriptor");
            }
            group.mode=static_cast<LayerGroupMode>(mode); parents.emplace_back(group.id,std::move(parent));
            if (!value.groups.insert(std::move(group))) m_reader.fail(IiscErrorCode::InvalidData,"invalid or duplicate group");
        }
        for (const auto &[id,parent] : parents)
            if (!value.groups.setParent(id,parent)) m_reader.fail(IiscErrorCode::InvalidData,"invalid group parent or cycle");
        const auto memberships=limitedCount(m_limits.maximumLayers,"group membership"); requireCollectionBytes(memberships,8);
        std::set<std::string> assigned;
        for (std::uint32_t i=0;i<memberships;++i) {
            auto layer=readString(); auto group=readString();
            if (group.empty() || !assigned.insert(layer).second || !value.groups.assign(std::move(layer),std::move(group)))
                m_reader.fail(IiscErrorCode::InvalidData,"invalid or duplicate group membership");
        }
        // Restore anchors only after parents and memberships; tree edits clear
        // references whose sibling moves, and decoded order is not an edit.
        for (auto &[id,anchor] : anchors)
            if (!value.groups.setEmptyGroupAnchor(id,std::move(anchor)))
                m_reader.fail(IiscErrorCode::InvalidData,"invalid group anchor");
        const auto links=limitedCount(m_limits.maximumLayerLinks,"layer link"); requireCollectionBytes(links,8);
        for (std::uint32_t i=0;i<links;++i) {
            auto first=readString(); auto second=readString();
            if (!value.links.connect(std::move(first),std::move(second))) m_reader.fail(IiscErrorCode::InvalidData,"invalid or duplicate layer link");
        }
        for (unsigned kind=0;kind<2;++kind) {
            const auto count=limitedCount(kind ? m_limits.maximumLayerGroups : m_limits.maximumLayers,"layer lock");
            requireCollectionBytes(count,5); std::set<std::string> seen;
            for (std::uint32_t i=0;i<count;++i) {
                auto id=readString(); const auto flags=m_reader.readU8();
                if (!flags || flags>static_cast<std::uint8_t>(LayerLock::All) || !seen.insert(id).second ||
                    !(kind ? value.locks.setGroup(std::move(id),static_cast<LayerLock>(flags)) :
                              value.locks.setLayer(std::move(id),static_cast<LayerLock>(flags))))
                    m_reader.fail(IiscErrorCode::InvalidData,"invalid or duplicate layer lock");
            }
        }
        if (version.minor >= 32) {
            const auto count=limitedCount(m_limits.maximumLayerSlices,"layer slice");
            requireCollectionBytes(count,8);
            value.slices.reserve(count);
            for (std::uint32_t i=0;i<count;++i) {
                auto id=readString();
                auto layer=readString();
                value.slices.push_back({std::move(id),std::move(layer)});
            }
        }
        if (version.minor >= 35) {
            const auto count=limitedCount(m_limits.maximumGuides,"document guide");
            requireCollectionBytes(count,17);value.guides.reserve(count);
            for (std::uint32_t i=0;i<count;++i) {
                auto id=readString();const auto orientation=m_reader.readU8();const auto position=m_reader.readDouble();
                auto artboard=readString();
                if (orientation>static_cast<std::uint8_t>(GuideOrientation::Horizontal))
                    m_reader.fail(IiscErrorCode::InvalidData,"invalid guide orientation");
                value.guides.push_back({std::move(id),static_cast<GuideOrientation>(orientation),position,std::move(artboard)});
            }
        }
        return value;
    }

    PublicationMetadata readPublication()
    {
        PublicationMetadata m;
        m.title=readMetadataString(); m.description=readMetadataString(); m.coverArtboardId=readMetadataString();
        const auto count=readMetadataCount("publication canvas");
        requireCollectionBytes(count,12); m.canvases.reserve(count);
        for (std::uint32_t i=0;i<count;++i)
            m.canvases.push_back({readMetadataString(),readMetadataString(),readMetadataString()});
        const auto settings=readMetadataCount("publication setting");
        requireCollectionBytes(settings,6);
        for (std::uint32_t i=0;i<settings;++i) {
            auto key=readMetadataString(); PublicationSetting value;
            const auto tag=m_reader.readU8();
            if (tag==0) value=readMetadataString();
            else if (tag==1) value=readBoolean();
            else m_reader.fail(IiscErrorCode::InvalidData,"unknown publication setting type");
            if (!m.settings.emplace(std::move(key),std::move(value)).second)
                m_reader.fail(IiscErrorCode::InvalidData,"duplicate publication setting name");
        }
        return m;
    }

    AudioAsset readAudioAsset()
    {
        AudioAsset asset;
        asset.id = readString();
        asset.sampleRate = m_reader.readU32();
        asset.channelCount = m_reader.readU16();
        const auto count = m_reader.readU64();
        addTotal(m_totals.audioSamples, count,
                 std::min(m_limits.maximumTotalAudioSamples,
                          m_limits.maximumContainerBytes / 2), "audio sample");
        requireCollectionBytes(count, sizeof(std::int16_t));
        if (count > asset.samples.max_size()) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          "audio sample count exceeds the platform address space");
        }
        asset.samples.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t sample = 0; sample < count; ++sample) {
            asset.samples.push_back(std::bit_cast<std::int16_t>(m_reader.readU16()));
        }
        return asset;
    }

    AudioTrackLayer readAudioTrack()
    {
        AudioTrackLayer track;
        track.id = readString();
        track.name = readString();
        track.muted = readBoolean();
        track.gainDb = m_reader.readDouble();
        const auto clipCount = m_reader.readU32();
        addTotal(m_totals.audioClips, clipCount,
                 m_limits.maximumTotalAudioClips, "audio clip");
        requireCollectionBytes(clipCount, 37);
        track.clips.reserve(clipCount);
        for (std::uint32_t clipIndex = 0; clipIndex < clipCount; ++clipIndex) {
            AudioClip clip;
            clip.id = readString();
            clip.name = readString();
            clip.assetId = readString();
            clip.startFrame = m_reader.readU32();
            clip.durationFrames = m_reader.readU32();
            clip.sourceOffsetSamples = m_reader.readU64();
            clip.gainDb = m_reader.readDouble();
            clip.enabled = readBoolean();
            track.clips.push_back(std::move(clip));
        }
        return track;
    }

    Layer readEditedLayer(const Document &document, FormatVersion version,
                          std::map<FrameIndex, std::vector<Keyframe>> &keys)
    {
        auto layer = readLayer(document, 0, version);
        for (auto &key : m_pendingKeyframes)
            keys[key.frame].push_back({layerProperties(layer).id, std::move(key.assetId)});
        m_pendingKeyframes.clear();
        return layer;
    }

    std::optional<StableDiffusionMetadata> readOptionalMetadata(FormatVersion version)
    {
        if (version.minor >= 2 && readBoolean()) return readStableDiffusionMetadata();
        return std::nullopt;
    }

    std::optional<PublicationMetadata> readOptionalPublication(FormatVersion version)
    {
        if (version.minor >= 22 && readBoolean()) return readPublication();
        return std::nullopt;
    }

    RasterLayer readEditTile(int width, int height) { return readRaster({}, {}, CanvasExtent{width, height}); }

private:
    void requireCollectionBytes(std::uint64_t count, std::uint64_t minimumBytes)
    {
        if (count > m_reader.remaining() / minimumBytes) {
            m_reader.fail(IiscErrorCode::TruncatedData,
                          "collection cannot fit its declared payload");
        }
    }

    void readAudio(Document &document)
    {
        const auto assetCount = limitedCount(m_limits.maximumAudioAssets, "audio asset");
        requireCollectionBytes(assetCount, 18);
        document.audioAssets.reserve(assetCount);
        for (std::uint32_t index = 0; index < assetCount; ++index) {
            document.audioAssets.push_back(readAudioAsset());
        }
        const auto trackCount = limitedCount(m_limits.maximumAudioTracks, "audio track");
        requireCollectionBytes(trackCount, 21);
        document.audioTracks.reserve(trackCount);
        for (std::uint32_t index = 0; index < trackCount; ++index) {
            document.audioTracks.push_back(readAudioTrack());
        }
    }

    std::uint32_t limitedCount(std::uint32_t maximum, const char *kind)
    {
        const std::uint32_t count = m_reader.readU32();
        if (count > maximum) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          std::string(kind) + " count exceeds the configured limit");
        }
        return count;
    }

    void addTotal(std::uint64_t &total,
                  std::uint64_t amount,
                  std::uint64_t maximum,
                  const char *kind)
    {
        if (!addWithin(total, amount, maximum)) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          std::string(kind) + " count exceeds the configured limit");
        }
    }

    std::string readStringWithLimit(std::uint32_t maximum,
                                    const char *kind)
    {
        const std::uint32_t size = m_reader.readU32();
        if (size > maximum) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          std::string(kind) + " length exceeds the configured limit");
        }
        addTotal(m_totals.stringBytes,
                 size,
                 m_limits.maximumTotalStringBytes,
                 "string byte");
        const std::span<const std::uint8_t> bytes = m_reader.readBytes(size);
        std::string value{reinterpret_cast<const char *>(bytes.data()), bytes.size()};
        if (!isValidUtf8(value)) {
            m_reader.fail(IiscErrorCode::InvalidData,
                          "serialized strings must contain canonical UTF-8");
        }
        return value;
    }

    std::string readString()
    {
        return readStringWithLimit(m_limits.maximumStringBytes, "string");
    }

    std::string readMetadataString()
    {
        return readStringWithLimit(m_limits.maximumMetadataStringBytes,
                                   "generation metadata string");
    }

    bool readBoolean()
    {
        const std::uint8_t value = m_reader.readU8();
        if (value > 1U) {
            m_reader.fail(IiscErrorCode::InvalidData, "boolean value must be zero or one");
        }
        return value != 0;
    }

    std::optional<std::uint32_t> readOptionalU32()
    {
        if (!readBoolean()) {
            return std::nullopt;
        }
        return m_reader.readU32();
    }

    std::optional<std::uint64_t> readOptionalU64()
    {
        if (!readBoolean()) {
            return std::nullopt;
        }
        return m_reader.readU64();
    }

    std::optional<double> readOptionalDouble()
    {
        if (!readBoolean()) {
            return std::nullopt;
        }
        return m_reader.readDouble();
    }

    std::uint32_t readMetadataCount(const char *kind)
    {
        const std::uint32_t count = limitedCount(m_limits.maximumMetadataEntries,
                                                 kind);
        addTotal(m_totals.metadataEntries,
                 count,
                 m_limits.maximumMetadataEntries,
                 "generation metadata entry");
        return count;
    }

    StableDiffusionMetadata readStableDiffusionMetadata()
    {
        StableDiffusionMetadata metadata;
        metadata.positivePrompt = readMetadataString();
        metadata.negativePrompt = readMetadataString();
        if (readBoolean()) {
            metadata.outputExtent = StableDiffusionImageExtent{
                m_reader.readU32(), m_reader.readU32(),
            };
        }
        metadata.batchSize = readOptionalU32();
        metadata.clipSkip = readOptionalU32();

        const std::uint32_t samplingPassCount =
            readMetadataCount("generation sampling pass");
        metadata.samplingPasses.reserve(samplingPassCount);
        for (std::uint32_t index = 0; index < samplingPassCount; ++index) {
            StableDiffusionSamplingPass pass;
            pass.nodeId = readMetadataString();
            pass.seed = readOptionalU64();
            pass.steps = readOptionalU32();
            pass.cfgScale = readOptionalDouble();
            pass.samplerName = readMetadataString();
            pass.scheduler = readMetadataString();
            pass.denoiseStrength = readOptionalDouble();
            pass.startStep = readOptionalU32();
            pass.endStep = readOptionalU32();
            metadata.samplingPasses.push_back(std::move(pass));
        }

        const std::uint32_t modelCount =
            readMetadataCount("generation model resource");
        metadata.models.reserve(modelCount);
        for (std::uint32_t index = 0; index < modelCount; ++index) {
            metadata.models.push_back({
                readMetadataString(),
                readMetadataString(),
                readMetadataString(),
                readMetadataString(),
                readMetadataString(),
            });
        }

        const std::uint32_t loraCount = readMetadataCount("generation LoRA");
        metadata.loras.reserve(loraCount);
        for (std::uint32_t index = 0; index < loraCount; ++index) {
            metadata.loras.push_back({
                readMetadataString(),
                readMetadataString(),
                m_reader.readDouble(),
                m_reader.readDouble(),
            });
        }

        metadata.software = readMetadataString();
        metadata.softwareVersion = readMetadataString();
        metadata.createdAt = readMetadataString();
        metadata.generationParametersText = readMetadataString();
        metadata.comfyUi.promptJson = readMetadataString();
        metadata.comfyUi.workflowJson = readMetadataString();

        const std::uint32_t comfyExtraCount =
            readMetadataCount("ComfyUI extension metadata");
        metadata.comfyUi.extraPngInfo.reserve(comfyExtraCount);
        for (std::uint32_t index = 0; index < comfyExtraCount; ++index) {
            metadata.comfyUi.extraPngInfo.push_back({
                readMetadataString(), readMetadataString(),
            });
        }

        const std::uint32_t extraParameterCount =
            readMetadataCount("generation extra parameter");
        metadata.extraParameters.reserve(extraParameterCount);
        for (std::uint32_t index = 0; index < extraParameterCount; ++index) {
            metadata.extraParameters.push_back({
                readMetadataString(), readMetadataString(),
            });
        }
        return metadata;
    }

    Point readPoint()
    {
        return {m_reader.readDouble(), m_reader.readDouble()};
    }

    PathCommand readPathCommand()
    {
        switch (m_reader.readU8()) {
        case 0:
            return MoveTo{readPoint()};
        case 1:
            return LineTo{readPoint()};
        case 2:
            return QuadraticTo{readPoint(), readPoint()};
        case 3:
            return CubicTo{readPoint(), readPoint(), readPoint()};
        case 4:
            return ClosePath{};
        default:
            m_reader.fail(IiscErrorCode::InvalidData, "unknown vector path command tag");
        }
    }

    RasterLayer readRaster(std::string_view asset = {},
                           std::optional<CanvasOrigin> chunk = {},
                           std::optional<CanvasExtent> requiredExtent = {})
    {
        const std::int32_t width = m_reader.readI32();
        const std::int32_t height = m_reader.readI32();
        if (requiredExtent && *requiredExtent != CanvasExtent{width, height})
            m_reader.fail(IiscErrorCode::InvalidData, "raster edit geometry does not match its target");
        const std::uint64_t declaredPixels = m_reader.readU64();
        std::uint64_t expectedPixels = 0;
        if (!pixelCountWithin(width,
                              height,
                              m_limits.maximumTotalRasterPixels,
                              expectedPixels)
            || declaredPixels != expectedPixels) {
            m_reader.fail(IiscErrorCode::InvalidData,
                          "raster dimensions do not match the declared pixel count");
        }
        addTotal(m_totals.rasterPixels,
                 expectedPixels,
                 m_limits.maximumTotalRasterPixels,
                 "raster pixel");

        const RasterEncoding encoding = static_cast<RasterEncoding>(m_reader.readU8());
        if (m_workingFile && encoding != RasterEncoding::RawArgb32) {
            m_reader.fail(IiscErrorCode::InvalidData, "working-file rasters must use fixed raw storage");
        }
        const std::uint64_t encodedByteCount = m_reader.readU64();
        if (m_rasterReader && !asset.empty()) {
            if (encoding != RasterEncoding::RawArgb32 || encodedByteCount != expectedPixels * 4U)
                m_reader.fail(IiscErrorCode::InvalidData, "invalid tiled raster descriptor");
            auto raster = (*m_rasterReader)(asset, width, height, chunk);
            if (raster.width != width || raster.height != height || raster.pixels.size() != expectedPixels)
                m_reader.fail(IiscErrorCode::InvalidData, "tile reader returned mismatched raster geometry");
            return raster;
        }
        const std::uint64_t encodedOffset = m_reader.offset();
        ByteReader encoded(m_reader.readBytes(encodedByteCount), encodedOffset);

        const std::uint64_t rawByteCount = expectedPixels * 4U;
        if (encoding == RasterEncoding::RawArgb32) {
            if (encodedByteCount != rawByteCount) {
                encoded.fail(IiscErrorCode::InvalidData,
                             "raw raster byte count does not match its pixel count");
            }
        } else if (encoding == RasterEncoding::RunLengthArgb32) {
            if (encodedByteCount % 8U != 0 || encodedByteCount >= rawByteCount) {
                encoded.fail(IiscErrorCode::InvalidData,
                             "run-length raster encoding is not canonical");
            }
        } else {
            encoded.fail(IiscErrorCode::InvalidData, "unknown raster encoding tag");
        }

        RasterLayer raster;
        raster.width = width;
        raster.height = height;
        raster.pixels.resize(static_cast<std::size_t>(expectedPixels));
        if (encoding == RasterEncoding::RawArgb32) {
            std::uint64_t runCount = 0;
            std::uint32_t priorPixel = 0;
            for (std::uint32_t &pixel : raster.pixels) {
                pixel = encoded.readU32();
                if (runCount == 0 || pixel != priorPixel) {
                    ++runCount;
                    priorPixel = pixel;
                }
            }
            if (!m_workingFile && runCount * 8U < rawByteCount) {
                encoded.fail(IiscErrorCode::InvalidData,
                             "raw raster must use the smaller canonical run-length encoding");
            }
        } else if (encoding == RasterEncoding::RunLengthArgb32) {
            std::uint64_t position = 0;
            bool hasPriorRun = false;
            std::uint32_t priorRunPixel = 0;
            while (!encoded.empty()) {
                const std::uint32_t length = encoded.readU32();
                const std::uint32_t pixel = encoded.readU32();
                if (length == 0 || length > expectedPixels - position) {
                    encoded.fail(IiscErrorCode::InvalidData,
                                 "run-length raster records exceed the pixel count");
                }
                if (hasPriorRun && pixel == priorRunPixel) {
                    encoded.fail(IiscErrorCode::InvalidData,
                                 "adjacent run-length records are not canonical");
                }
                std::fill_n(raster.pixels.begin() + static_cast<std::ptrdiff_t>(position),
                            length,
                            pixel);
                position += length;
                priorRunPixel = pixel;
                hasPriorRun = true;
            }
            if (position != expectedPixels) {
                encoded.fail(IiscErrorCode::InvalidData,
                             "run-length raster records do not fill the declared pixels");
            }
        }
        if (!encoded.empty()) {
            encoded.fail(IiscErrorCode::TrailingData,
                         "raster record contains unconsumed encoded bytes");
        }
        return raster;
    }

    VectorAsset readVector(std::string id,FormatVersion version)
    {
        VectorAsset vector;
        vector.id = std::move(id);
        vector.viewport = {m_reader.readI32(), m_reader.readI32()};
        std::uint64_t viewportPixels = 0;
        if (!pixelCountWithin(vector.viewport.width,
                              vector.viewport.height,
                              m_limits.maximumCanvasPixels,
                              viewportPixels)) {
            m_reader.fail(IiscErrorCode::LimitExceeded,
                          "vector viewport exceeds the configured canvas limit");
        }

        const std::uint32_t pathCount = m_reader.readU32();
        addTotal(m_totals.vectorPaths,
                 pathCount,
                 m_limits.maximumTotalVectorPaths,
                 "vector path");
        vector.paths.reserve(pathCount);
        for (std::uint32_t pathIndex = 0; pathIndex < pathCount; ++pathIndex) {
            VectorPath path;
            const std::uint32_t commandCount = m_reader.readU32();
            addTotal(m_totals.pathCommands,
                     commandCount,
                     m_limits.maximumTotalPathCommands,
                     "vector command");
            path.commands.reserve(commandCount);
            for (std::uint32_t commandIndex = 0;
                 commandIndex < commandCount;
                 ++commandIndex) {
                path.commands.push_back(readPathCommand());
            }
            if (readBoolean()) {
                path.fill = SolidPaint{m_reader.readU32()};
            }
            if (readBoolean()) {
                path.stroke = StrokeStyle{SolidPaint{m_reader.readU32()},
                                          m_reader.readDouble()};
            }
            vector.paths.push_back(std::move(path));
        }
        if (version.minor>=26 && readBoolean()) {
            ShapeExpression shape; shape.root=m_reader.readU32(); shape.color=m_reader.readU32();
            const auto count=m_reader.readU32();
            if (count>4096) m_reader.fail(IiscErrorCode::LimitExceeded,"shape expression node limit exceeded");
            addTotal(m_totals.shapeNodes,count,m_limits.maximumTotalShapeNodes,"shape expression node");
            requireCollectionBytes(count,57); shape.nodes.reserve(count);
            for (std::uint32_t i=0;i<count;++i) {
                ShapeExpressionNode node; node.kind=static_cast<ShapeExpressionKind>(m_reader.readU8());
                node.first=m_reader.readU32(); node.second=m_reader.readU32();
                for (auto *field:{&node.transform.m11,&node.transform.m12,&node.transform.m21,&node.transform.m22,
                                  &node.transform.translationX,&node.transform.translationY}) *field=m_reader.readDouble();
                shape.nodes.push_back(node);
            }
            vector.shape=std::move(shape);
        }
        return vector;
    }

    ChunkedRasterAsset readChunkedRaster(std::string id)
    {
        ChunkedRasterAsset chunked;
        chunked.id = std::move(id);
        const std::uint32_t chunkCount = limitedCount(m_limits.maximumRasterChunks,
                                                       "raster chunk");
        addTotal(m_totals.rasterChunks,
                 chunkCount,
                 m_limits.maximumRasterChunks,
                 "raster chunk");
        chunked.chunks.reserve(chunkCount);
        for (std::uint32_t index = 0; index < chunkCount; ++index) {
            const auto column = m_reader.readI32();
            const auto row = m_reader.readI32();
            chunked.chunks.push_back({column, row, readRaster(chunked.id, CanvasOrigin{column, row})});
        }
        return chunked;
    }

    RasterBlendMode readBlendMode(FormatVersion version)
    {
        const auto tag = m_reader.readU8();
        switch (tag) {
        case 0:
            return RasterBlendMode::SourceOver;
        case 1:
            return RasterBlendMode::Multiply;
        case 2:
            return RasterBlendMode::Screen;
        case 3:
            return RasterBlendMode::Overlay;
        default:
            if (version.minor >= 20 && tag <= 26) return static_cast<RasterBlendMode>(tag + 1);
            m_reader.fail(IiscErrorCode::InvalidData, "unknown layer blend mode tag");
        }
    }

    LayerAppearance readLayerAppearance(FormatVersion version)
    {
        LayerAppearance a;
        a.fillOpacity = m_reader.readDouble(); a.clippedToBelow = readBoolean(); a.blendClippedAsGroup = readBoolean();
        const auto mask = [&]() -> std::optional<LayerMask> {
            if (!readBoolean()) return std::nullopt;
            LayerMask m; m.assetId = readString(); m.enabled = readBoolean(); m.inverted = readBoolean();
            m.linkedToLayer = readBoolean(); m.channel = static_cast<MaskChannel>(m_reader.readU8());
            m.density = m_reader.readDouble(); m.featherRadius = m_reader.readDouble(); m.outsideCoverage = m_reader.readDouble();
            for (auto *field : {&m.transform.m11, &m.transform.m12, &m.transform.m21, &m.transform.m22,
                               &m.transform.translationX, &m.transform.translationY}) *field = m_reader.readDouble();
            return m;
        };
        a.rasterMask = mask(); a.vectorMask = mask(); a.filterMask = mask();
        const auto count = m_reader.readU32();
        if (count > m_limits.maximumFiltersPerLayer || count > 64)
            m_reader.fail(IiscErrorCode::LimitExceeded, "layer filter budget exceeded");
        addTotal(m_totals.layerFilters, count, m_limits.maximumTotalLayerFilters, "layer filter");
        a.filters.reserve(count);
        const auto field = [&](auto &value) {
            using T = std::remove_cvref_t<decltype(value)>;
            if constexpr (std::is_same_v<T, double>) value = m_reader.readDouble();
            else if constexpr (std::is_same_v<T, bool>) value = readBoolean();
            else if constexpr (std::is_enum_v<T>) value = static_cast<T>(m_reader.readU8());
            else if constexpr (std::is_signed_v<T>) value = m_reader.readI32();
            else value = m_reader.readU32();
        };
        for (std::uint32_t i = 0; i < count; ++i) {
            LayerFilter filter; filter.name = readString(); filter.enabled = readBoolean(); filter.opacity = m_reader.readDouble();
            filter.blendMode = readBlendMode(version); const auto kind = m_reader.readU8();
            if (kind == 0) { RasterEffect e; detail::visitRasterEffectFields(e, field); filter.operation = e; }
            else if (kind == 1) { ColorAdjustment c; detail::visitColorAdjustmentFields(c, field); filter.operation = c; }
            else m_reader.fail(IiscErrorCode::InvalidData, "unknown layer filter operation tag");
            a.filters.push_back(std::move(filter));
        }
        if (readBoolean()) {
            BlendIf ranges; ranges.channel = static_cast<BlendIfChannel>(m_reader.readU8());
            for (auto *r : {&ranges.source, &ranges.backdrop})
                for (auto *v : {&r->black, &r->blackFade, &r->whiteFade, &r->white}) *v = m_reader.readDouble();
            a.blendIf = ranges;
        }
        if (version.minor >= 21) {
            a.maskStackEnabled = readBoolean();
            const auto count = m_reader.readU32();
            if (count > m_limits.maximumMaskStackEntriesPerLayer || count > 4096)
                m_reader.fail(IiscErrorCode::LimitExceeded, "mask stack budget exceeded");
            addTotal(m_totals.maskStackEntries, count, m_limits.maximumTotalMaskStackEntries, "mask stack");
            requireCollectionBytes(count, 87);
            a.maskStack.reserve(count);
            for (std::uint32_t i = 0; i < count; ++i) {
                LayerMaskEntry entry; entry.id = readString(); entry.name = readString();
                entry.combine = static_cast<MaskCombineMode>(m_reader.readU8());
                const auto decoded = mask();
                if (!decoded) m_reader.fail(IiscErrorCode::InvalidData, "mask stack operand requires a mask");
                entry.mask = *decoded; a.maskStack.push_back(std::move(entry));
            }
        }
        if (version.minor >= 25) {
            const auto count=m_reader.readU32();
            if (count>64 || count>m_limits.maximumStylesPerLayer)
                m_reader.fail(IiscErrorCode::LimitExceeded,"layer style budget exceeded");
            addTotal(m_totals.layerStyles,count,m_limits.maximumTotalLayerStyles,"layer style");
            requireCollectionBytes(count,38); a.styles.effects.reserve(count);
            for (std::uint32_t i=0;i<count;++i) {
                LayerStyle effect; effect.kind=static_cast<LayerStyleKind>(m_reader.readU8());
                effect.enabled=readBoolean(); effect.color=m_reader.readU32(); effect.opacity=m_reader.readDouble();
                effect.radius=m_reader.readDouble(); effect.offsetX=m_reader.readDouble(); effect.offsetY=m_reader.readDouble();
                a.styles.effects.push_back(effect);
            }
        }
        return a;
    }

    MlsdAsset readMlsdAsset(const std::string &id)
    {
        MlsdAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU32();
        addTotal(m_totals.mlsdSegments,count,m_limits.maximumMlsdSegments,"MLSD segment");
        if (count>100000) m_reader.fail(IiscErrorCode::LimitExceeded,"too many MLSD segments in one asset");
        requireCollectionBytes(count,45);
        asset.segments.reserve(count);
        for (std::uint32_t i=0;i<count;++i) {
            MlsdSegment line; line.id=readString(); line.x1=m_reader.readDouble(); line.y1=m_reader.readDouble();
            line.x2=m_reader.readDouble(); line.y2=m_reader.readDouble(); line.confidence=m_reader.readDouble(); line.enabled=readBoolean();
            asset.segments.push_back(std::move(line));
        }
        return asset;
    }

    CannyAsset readCannyAsset(const std::string &id)
    {
        CannyAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"canny dimensions do not match sample count");
        }
        addTotal(m_totals.cannySamples,count,m_limits.maximumCannySamples,"canny sample");
        requireCollectionBytes(count,1);
        if (count>asset.mask.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"canny exceeds address space");
        asset.mask.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.mask.push_back(m_reader.readU8());
        return asset;
    }

    ScribbleAsset readScribbleAsset(const std::string &id)
    {
        ScribbleAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"scribble dimensions do not match sample count");
        }
        addTotal(m_totals.scribbleSamples,count,m_limits.maximumScribbleSamples,"scribble sample");
        requireCollectionBytes(count,1);
        if (count>asset.mask.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"scribble exceeds address space");
        asset.mask.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.mask.push_back(m_reader.readU8());
        return asset;
    }

    LineArtAsset readLineArtAsset(const std::string &id)
    {
        LineArtAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"lineArt dimensions do not match sample count");
        }
        addTotal(m_totals.lineArtSamples,count,m_limits.maximumLineArtSamples,"lineArt sample");
        requireCollectionBytes(count,8);
        if (count>asset.coverage.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"lineArt exceeds address space");
        asset.coverage.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.coverage.push_back(m_reader.readDouble());
        return asset;
    }

    NormalMapAsset readNormalMapAsset(const std::string &id)
    {
        NormalMapAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"normalMap dimensions do not match sample count");
        }
        addTotal(m_totals.normalMapSamples,count,m_limits.maximumNormalMapSamples,"normalMap sample");
        requireCollectionBytes(count,25);
        if (count>asset.samples.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"normalMap exceeds address space");
        asset.samples.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.samples.push_back({m_reader.readDouble(),m_reader.readDouble(),m_reader.readDouble(),readBoolean()});
        return asset;
    }

    ShuffleAsset readShuffleAsset(const std::string &id)
    {
        ShuffleAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"shuffle dimensions do not match sample count");
        }
        addTotal(m_totals.shuffleSamples,count,m_limits.maximumShuffleSamples,"shuffle sample");
        requireCollectionBytes(count,3);
        if (count>asset.colors.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"shuffle exceeds address space");
        asset.colors.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.colors.push_back({m_reader.readU8(),m_reader.readU8(),m_reader.readU8()});
        return asset;
    }

    TileAsset readTileAsset(const std::string &id)
    {
        TileAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"tile dimensions do not match sample count");
        }
        addTotal(m_totals.tileSamples,count,m_limits.maximumTileSamples,"tile sample");
        requireCollectionBytes(count,3);
        if (count>asset.colors.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"tile exceeds address space");
        asset.colors.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.colors.push_back({m_reader.readU8(),m_reader.readU8(),m_reader.readU8()});
        return asset;
    }

    ReferenceAsset readReferenceAsset(const std::string &id)
    {
        ReferenceAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"reference dimensions do not match sample count");
        }
        addTotal(m_totals.referenceSamples,count,m_limits.maximumReferenceSamples,"reference sample");
        requireCollectionBytes(count,3);
        if (count>asset.colors.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"reference exceeds address space");
        asset.colors.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.colors.push_back({m_reader.readU8(),m_reader.readU8(),m_reader.readU8()});
        return asset;
    }

    IpAdapterTensor readIpAdapterTensor()
    {
        IpAdapterTensor tensor; tensor.tokenCount=m_reader.readU32(); tensor.channelCount=m_reader.readU32();
        const auto count=m_reader.readU64();
        if (!tensor.tokenCount || !tensor.channelCount || std::uint64_t(tensor.tokenCount)*tensor.channelCount!=count)
            m_reader.fail(IiscErrorCode::InvalidData,"IP-Adapter tensor shape does not match value count");
        addTotal(m_totals.ipAdapterValues,count,m_limits.maximumIpAdapterValues,"IP-Adapter value");
        requireCollectionBytes(count,4);
        if (count>tensor.values.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"IP-Adapter tensor exceeds address space");
        tensor.values.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) tensor.values.push_back(std::bit_cast<float>(m_reader.readU32()));
        return tensor;
    }

    IpAdapterAsset readIpAdapterAsset(const std::string &id)
    {
        IpAdapterAsset asset; asset.id=id; auto &d=asset.descriptor;
        const auto stage=m_reader.readU8();
        if (stage>static_cast<std::uint8_t>(IpAdapterEmbeddingStage::ProjectedTokens))
            m_reader.fail(IiscErrorCode::InvalidData,"unknown IP-Adapter embedding stage");
        d.stage=static_cast<IpAdapterEmbeddingStage>(stage);
        for (auto *text:{&d.encoderId,&d.encoderRevision,&d.adapterId,&d.adapterRevision,&d.baseModelId,&d.preprocessingId}) *text=readString();
        asset.conditional=readIpAdapterTensor();
        if (readBoolean()) asset.unconditional=readIpAdapterTensor();
        return asset;
    }

    DepthAsset readDepthAsset(const std::string &id)
    {
        DepthAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU64();
        std::uint64_t expected=0;
        if (!pixelCountWithin(asset.viewport.width,asset.viewport.height,
                std::numeric_limits<std::uint64_t>::max(),expected) || count!=expected) {
            m_reader.fail(IiscErrorCode::InvalidData,"depth dimensions do not match sample count");
        }
        addTotal(m_totals.depthSamples,count,m_limits.maximumDepthSamples,"depth sample");
        requireCollectionBytes(count,8);
        if (count>asset.values.max_size()) m_reader.fail(IiscErrorCode::LimitExceeded,"depth exceeds address space");
        asset.values.reserve(static_cast<std::size_t>(count));
        for (std::uint64_t i=0;i<count;++i) asset.values.push_back(m_reader.readDouble());
        return asset;
    }

    PoseAsset readPoseAsset(const std::string &id)
    {
        PoseAsset asset; asset.id=id; asset.viewport={m_reader.readI32(),m_reader.readI32()};
        const auto count=m_reader.readU32(); addTotal(m_totals.posePeople,count,m_limits.maximumPosePeople,"pose person");
        if (count>64) m_reader.fail(IiscErrorCode::LimitExceeded,"pose asset exceeds 64 people");
        requireCollectionBytes(count,17+PosePersonAnchorCount*27);
        for (std::uint32_t i=0;i<count;++i) {
            PosePerson person; person.id=readString(); person.name=readString(); person.trackId=readString(); person.enabled=readBoolean();
            for (unsigned group=0;group<static_cast<unsigned>(PoseGroup::Count);++group) for (auto &a:poseAnchors(person,static_cast<PoseGroup>(group))) {
                a.x=m_reader.readDouble(); a.y=m_reader.readDouble(); a.z=readOptionalDouble(); a.confidence=m_reader.readDouble();
                const auto visibility=m_reader.readU8();
                if (visibility>static_cast<std::uint8_t>(PoseVisibility::Occluded)) m_reader.fail(IiscErrorCode::InvalidData,"unknown pose visibility");
                a.visibility=static_cast<PoseVisibility>(visibility); a.locked=readBoolean();
            }
            const auto expressions=m_reader.readU32(); addTotal(m_totals.poseExpressions,expressions,m_limits.maximumPoseExpressions,"pose expression");
            if (expressions>128) m_reader.fail(IiscErrorCode::LimitExceeded,"too many person expressions");
            requireCollectionBytes(expressions,20);
            for (std::uint32_t j=0;j<expressions;++j) {
                PoseExpression expression; expression.id=readString(); expression.name=readString(); expression.weight=m_reader.readDouble();
                const auto deltas=m_reader.readU32(); addTotal(m_totals.poseDeltas,deltas,m_limits.maximumPoseDeltas,"pose delta");
                if (deltas>PosePersonAnchorCount) m_reader.fail(IiscErrorCode::LimitExceeded,"too many expression deltas");
                requireCollectionBytes(deltas,29);
                for (std::uint32_t k=0;k<deltas;++k) {
                    const auto group=m_reader.readU8(); if (group>=static_cast<std::uint8_t>(PoseGroup::Count)) m_reader.fail(IiscErrorCode::InvalidData,"unknown pose group");
                    expression.deltas.push_back({static_cast<PoseGroup>(group),m_reader.readU32(),m_reader.readDouble(),m_reader.readDouble(),m_reader.readDouble()});
                }
                person.expressions.push_back(std::move(expression));
            }
            asset.people.push_back(std::move(person));
        }
        return asset;
    }

    SemanticSegmentLayer readSemanticSegment()
    {
        SemanticSegmentLayer layer;
        auto &control = layer.control; auto &value = layer.segmentation;
        control.enabled = readBoolean();
        control.modelId = readString(); control.modelRevision = readString();
        control.conditioningScale = m_reader.readDouble(); control.guidanceStart = m_reader.readDouble(); control.guidanceEnd = m_reader.readDouble();
        value.taxonomy.id = readString(); value.taxonomy.version = readString(); value.taxonomy.sourceUri = readString();
        value.voidMaskColor = m_reader.readU32(); value.voidControlColor = m_reader.readU32();
        const auto classes = m_reader.readU32();
        addTotal(m_totals.semanticClasses, classes, m_limits.maximumSemanticClasses, "semantic class");
        requireCollectionBytes(classes, 33);
        for (std::uint32_t i = 0; i < classes; ++i) {
            SemanticClass entry; entry.id = m_reader.readU32();
            entry.key = readString(); entry.name = readString(); entry.description = readString(); entry.category = readString(); entry.externalId = readString();
            entry.parentId = readOptionalU32(); entry.controlColor = m_reader.readU32();
            const auto aliases = m_reader.readU32();
            addTotal(m_totals.semanticEntries, aliases, m_limits.maximumSemanticEntries, "semantic alias");
            requireCollectionBytes(aliases, 4);
            for (std::uint32_t j = 0; j < aliases; ++j) { entry.aliases.push_back(readString()); }
            value.taxonomy.classes.push_back(std::move(entry));
        }
        const auto regions = m_reader.readU32();
        addTotal(m_totals.semanticRegions, regions, m_limits.maximumSemanticRegions, "semantic region");
        requireCollectionBytes(regions, 35);
        for (std::uint32_t i = 0; i < regions; ++i) {
            SemanticRegion region; region.id = m_reader.readU32(); region.classId = m_reader.readU32(); region.maskColor = m_reader.readU32();
            region.name = readString(); region.description = readString(); region.generator = readString(); region.sourceReference = readString();
            region.instanceId = readOptionalU32(); region.confidence = readOptionalDouble();
            const auto origin = m_reader.readU8();
            if (origin > static_cast<std::uint8_t>(SemanticOrigin::Model)) { m_reader.fail(IiscErrorCode::InvalidData, "unknown semantic origin"); }
            region.origin = static_cast<SemanticOrigin>(origin);
            const auto attributes = m_reader.readU32();
            addTotal(m_totals.semanticEntries, attributes, m_limits.maximumSemanticEntries, "semantic attribute");
            requireCollectionBytes(attributes, 8);
            for (std::uint32_t j = 0; j < attributes; ++j) { region.attributes.push_back({readString(), readString()}); }
            value.regions.push_back(std::move(region));
        }
        return layer;
    }

    ContentKind readContentKind(FormatVersion version)
    {
        switch (m_reader.readU8()) {
        case 0:
            return ContentKind::Raster;
        case 1:
            return ContentKind::Vector;
        case 8:
            if (version.minor >= 13) return ContentKind::NormalMap;
            m_reader.fail(IiscErrorCode::InvalidData,"normal map content requires format 1.13");
        case 9:
            if (version.minor >= 14) return ContentKind::Shuffle;
            m_reader.fail(IiscErrorCode::InvalidData,"shuffle content requires format 1.14");
        case 10:
            if (version.minor >= 15) return ContentKind::Tile;
            m_reader.fail(IiscErrorCode::InvalidData,"tile content requires format 1.15");
        case 12:
            if (version.minor >= 17) return ContentKind::IpAdapter;
            m_reader.fail(IiscErrorCode::InvalidData,"IP-Adapter content requires format 1.17");
        case 11:
            if (version.minor >= 16) return ContentKind::Reference;
            m_reader.fail(IiscErrorCode::InvalidData,"reference content requires format 1.16");
        case 7:
            if (version.minor >= 12) return ContentKind::Mlsd;
            m_reader.fail(IiscErrorCode::InvalidData,"MLSD content requires format 1.12");
        case 5:
            if (version.minor >= 11) return ContentKind::Canny;
            m_reader.fail(IiscErrorCode::InvalidData,"canny content requires format 1.11");
        case 6:
            if (version.minor >= 11) return ContentKind::Scribble;
            m_reader.fail(IiscErrorCode::InvalidData,"scribble content requires format 1.11");
        case 4:
            if (version.minor >= 10) return ContentKind::LineArt;
            m_reader.fail(IiscErrorCode::InvalidData,"line art content requires format 1.10");
        case 3:
            if (version.minor >= 9) return ContentKind::Depth;
            m_reader.fail(IiscErrorCode::InvalidData,"depth content requires format 1.9");
        case 2:
            if (version.minor >= 8) return ContentKind::Pose;
            m_reader.fail(IiscErrorCode::InvalidData,"pose content requires format 1.8");
        default:
            m_reader.fail(IiscErrorCode::InvalidData, "unknown content kind tag");
        }
    }

    Layer readLayer(const Document &document,
                    std::size_t layerIndex,
                    FormatVersion version)
    {
        LayerProperties properties;
        properties.id = readString();
        properties.name = readString();
        properties.visible = readBoolean();
        properties.opacity = m_reader.readDouble();
        properties.transform.m11 = m_reader.readDouble();
        properties.transform.m12 = m_reader.readDouble();
        properties.transform.m21 = m_reader.readDouble();
        properties.transform.m22 = m_reader.readDouble();
        properties.transform.translationX = m_reader.readDouble();
        properties.transform.translationY = m_reader.readDouble();
        properties.blendMode = readBlendMode(version);
        if (version.minor >= 18 && readBoolean()) properties.artboardId = readString();

        std::optional<LayerKind> declaredKind;
        if (version.minor >= 19) {
            const auto tag = m_reader.readU8();
            if (tag <= static_cast<std::uint8_t>(LayerKind::DynamicVector))
                declaredKind = static_cast<LayerKind>(tag);
            else if (tag != 255U)
                m_reader.fail(IiscErrorCode::InvalidData, "unknown visual layer type tag");
        }
        if (version.minor >= 20) properties.appearance = readLayerAppearance(version);
        const auto finish = [&](Layer layer) {
            if (version.minor >= 19 && layerKind(layer) != declaredKind)
                m_reader.fail(IiscErrorCode::InvalidData, "layer type does not match its content");
            return layer;
        };
        LayerSource source;
        ContentKind kind = ContentKind::Raster;
        const std::uint8_t sourceKind = m_reader.readU8();
        if (sourceKind == 0) {
            StaticSource staticSource{readString()};
            const Asset *asset = findAsset(document, staticSource.assetId);
            if (!asset) {
                m_reader.fail(IiscErrorCode::InvalidData,
                              "static layer source references an unknown asset id");
            }
            kind = contentKind(*asset);
            source = std::move(staticSource);
        } else if (sourceKind == 1) {
            KeyframedSource keyframed;
            kind = readContentKind(version);
            const std::uint32_t keyframeCount = m_reader.readU32();
            addTotal(m_totals.keyframes,
                     keyframeCount,
                     m_limits.maximumTotalKeyframes,
                     "keyframe");
            if (keyframeCount > m_pendingKeyframes.max_size()
                    - m_pendingKeyframes.size()) {
                m_reader.fail(IiscErrorCode::LimitExceeded,
                              "keyframe count exceeds the platform address space");
            }
            keyframed.frameIndices.reserve(keyframeCount);
            std::optional<FrameIndex> priorFrame;
            for (std::uint32_t index = 0; index < keyframeCount; ++index) {
                const FrameIndex frame = m_reader.readU32();
                if (priorFrame && frame <= *priorFrame) {
                    m_reader.fail(IiscErrorCode::InvalidData,
                                  "layer keyframe positions must be strictly increasing");
                }
                priorFrame = frame;
                keyframed.frameIndices.push_back(frame);
                addTotal(m_totals.stringBytes,
                         properties.id.size(),
                         m_limits.maximumTotalStringBytes,
                         "frame-owned layer-id byte");
                m_pendingKeyframes.push_back({
                    frame,
                    layerIndex,
                    readString(),
                });
            }
            source = std::move(keyframed);
        } else {
            m_reader.fail(IiscErrorCode::InvalidData, "unknown layer source tag");
        }
        if (version.minor >= 3 && readBoolean()) {
            properties.frameRange = LayerFrameRange{
                m_reader.readU32(),
                m_reader.readU32(),
            };
        }
        std::optional<SemanticSegmentLayer> semantic;
        std::optional<PoseLayer> pose;
        std::optional<DepthLayer> depth;
        std::optional<ReferenceLayer> reference;
        std::optional<IpAdapterLayer> ipAdapter;
        std::optional<TileLayer> tile;
        std::optional<ShuffleLayer> shuffle;
        std::optional<NormalMapLayer> normalMap;
        std::optional<LineArtLayer> lineArt;
        std::optional<CannyLayer> canny;
        std::optional<MlsdLayer> mlsd;
        std::optional<ScribbleLayer> scribble;
        if (version.minor >= 7) {
            const auto role = m_reader.readU8();
            if (role > (version.minor >= 17 ? 12 : (version.minor >= 16 ? 11 : (version.minor >= 15 ? 10 : (version.minor >= 14 ? 9 : (version.minor >= 13 ? 8 : (version.minor >= 12 ? 7 : (version.minor >= 11 ? 6 : (version.minor >= 10 ? 4 : (version.minor >= 9 ? 3 : (version.minor >= 8 ? 2 : 1))))))))))) { m_reader.fail(IiscErrorCode::InvalidData, "unknown layer role tag"); }
            if (role == 1) {
                if (kind != ContentKind::Raster) { m_reader.fail(IiscErrorCode::InvalidData, "semantic layers require raster content"); }
                semantic = readSemanticSegment();
            }
            if (role == 7) {
                if (kind != ContentKind::Mlsd) m_reader.fail(IiscErrorCode::InvalidData,"mlsd layer requires mlsd asset");
                mlsd.emplace(); auto &c=mlsd->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 5) {
                if (kind != ContentKind::Canny) m_reader.fail(IiscErrorCode::InvalidData,"canny layer requires canny asset");
                canny.emplace(); auto &c=canny->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 6) {
                if (kind != ContentKind::Scribble) m_reader.fail(IiscErrorCode::InvalidData,"scribble layer requires scribble asset");
                scribble.emplace(); auto &c=scribble->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 4) {
                if (kind != ContentKind::LineArt) m_reader.fail(IiscErrorCode::InvalidData,"lineArt layer requires lineArt asset");
                lineArt.emplace(); auto &c=lineArt->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 8) {
                if (kind != ContentKind::NormalMap) m_reader.fail(IiscErrorCode::InvalidData,"normalMap layer requires normalMap asset");
                normalMap.emplace(); auto &c=normalMap->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 9) {
                if (kind != ContentKind::Shuffle) m_reader.fail(IiscErrorCode::InvalidData,"shuffle layer requires shuffle asset");
                shuffle.emplace(); auto &c=shuffle->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 10) {
                if (kind != ContentKind::Tile) m_reader.fail(IiscErrorCode::InvalidData,"tile layer requires tile asset");
                tile.emplace(); auto &c=tile->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 12) {
                if (kind != ContentKind::IpAdapter) m_reader.fail(IiscErrorCode::InvalidData,"IP-Adapter layer requires embedding asset");
                ipAdapter.emplace(); auto &c=ipAdapter->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 11) {
                if (kind != ContentKind::Reference) m_reader.fail(IiscErrorCode::InvalidData,"reference layer requires reference asset");
                reference.emplace(); auto &c=reference->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
                const auto mode=m_reader.readU8();
                if (mode>static_cast<std::uint8_t>(ReferenceMode::AttentionAdaIN)) m_reader.fail(IiscErrorCode::InvalidData,"unknown reference mode");
                reference->reference.mode=static_cast<ReferenceMode>(mode);
                reference->reference.styleFidelity=m_reader.readDouble();
            }
            if (role == 3) {
                if (kind != ContentKind::Depth) m_reader.fail(IiscErrorCode::InvalidData,"depth layer requires depth asset");
                depth.emplace(); auto &c=depth->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
            if (role == 2) {
                if (kind != ContentKind::Pose) m_reader.fail(IiscErrorCode::InvalidData,"pose layer requires pose asset");
                pose.emplace(); auto &c=pose->control; c.enabled=readBoolean(); c.modelId=readString(); c.modelRevision=readString();
                c.conditioningScale=m_reader.readDouble(); c.guidanceStart=m_reader.readDouble(); c.guidanceEnd=m_reader.readDouble();
            }
        }
        if (version.minor >= 6) {
            const auto count = m_reader.readU32();
            addTotal(m_totals.motionKeyframes, count, m_limits.maximumTotalMotionKeyframes, "motion key");
            requireCollectionBytes(count, 69);
            properties.motion.reserve(count);
            for (std::uint32_t index = 0; index < count; ++index) {
                MotionKeyframe key;
                key.frame = m_reader.readU32();
                key.value.position = readPoint();
                key.value.scale = readPoint();
                key.value.anchor = readPoint();
                key.value.rotationDegrees = m_reader.readDouble();
                key.value.opacity = m_reader.readDouble();
                const auto interpolation = m_reader.readU8();
                if (interpolation > static_cast<std::uint8_t>(MotionInterpolation::SmoothStep)) {
                    m_reader.fail(IiscErrorCode::InvalidData, "unknown motion interpolation tag");
                }
                key.interpolation = static_cast<MotionInterpolation>(interpolation);
                properties.motion.push_back(key);
            }
            if (kind == ContentKind::Video) {
                VideoPlayback playback;
                playback.sourceInFrame = m_reader.readU32();
                playback.sourceOutFrame = readOptionalU32();
                const auto behavior = m_reader.readU8();
                if (behavior > static_cast<std::uint8_t>(VideoEndBehavior::Hold)) {
                    m_reader.fail(IiscErrorCode::InvalidData, "unknown video end behavior tag");
                }
                playback.endBehavior = static_cast<VideoEndBehavior>(behavior);
                if (version.minor>=31) {
                    const auto mappedCount=m_reader.readU32();
                    addTotal(m_totals.videoFrameMappings,mappedCount,m_limits.maximumTotalVideoFrameMappings,"video frame mapping");
                    requireCollectionBytes(mappedCount,1);
                    playback.frameMap.reserve(mappedCount);
                    for (std::uint32_t index=0;index<mappedCount;++index)
                        playback.frameMap.push_back(readOptionalU32());
                }
                if (version.minor>=36) {
                    const auto count=m_reader.readU32();
                    addTotal(m_totals.videoFrameMappings,count,m_limits.maximumTotalVideoFrameMappings,"edited video frames");
                    requireCollectionBytes(count,8);
                    playback.editedFrames.reserve(count);
                    for (std::uint32_t index=0;index<count;++index)
                        playback.editedFrames.push_back({m_reader.readU32(),readString()});
                }
                return finish(VideoLayer{std::move(properties), std::move(source), playback});
            }
        }
        std::vector<DynamicVideoOriginal> originals;
        std::optional<DynamicVideoFootage> sourceFootage;
        // A keyframed conditioning layer can have DynamicBitmap as its
        // representation without being a DynamicBitmapLayer. Only that
        // concrete artwork type writes the optional original-video fields.
        const bool dynamicBitmapArtwork=declaredKind==LayerKind::DynamicBitmap &&
                                        kind==ContentKind::Raster && !semantic;
        if (version.minor>=37 && dynamicBitmapArtwork) {
            const auto count=m_reader.readU32();
            addTotal(m_totals.videoFrameMappings,count,m_limits.maximumTotalVideoFrameMappings,"original video frames");
            requireCollectionBytes(count,8);
            originals.reserve(count);
            for (std::uint32_t index=0;index<count;++index) originals.push_back({m_reader.readU32(),readString()});
        }
        if (version.minor>=40 && dynamicBitmapArtwork && readBoolean()) {
            DynamicVideoFootage footage;footage.frameRate={m_reader.readU32(),m_reader.readU32()};
            const auto count=m_reader.readU32();
            addTotal(m_totals.videoFrameMappings,count,m_limits.maximumTotalVideoFrameMappings,"original video footage");
            requireCollectionBytes(count,4);footage.frames.reserve(count);
            for (std::uint32_t index=0;index<count;++index) footage.frames.push_back(readString());
            sourceFootage=std::move(footage);
        }
        if (mlsd) { mlsd->properties=std::move(properties); mlsd->source=std::move(source); return finish(std::move(*mlsd)); }
        if (kind==ContentKind::Mlsd) m_reader.fail(IiscErrorCode::InvalidData,"MLSD content requires an MLSD layer role");
        if (canny) { canny->properties=std::move(properties); canny->source=std::move(source); return finish(std::move(*canny)); }
        if (kind==ContentKind::Canny) m_reader.fail(IiscErrorCode::InvalidData,"line art content requires a line art layer role");
        if (scribble) { scribble->properties=std::move(properties); scribble->source=std::move(source); return finish(std::move(*scribble)); }
        if (kind==ContentKind::Scribble) m_reader.fail(IiscErrorCode::InvalidData,"line art content requires a line art layer role");
        if (lineArt) { lineArt->properties=std::move(properties); lineArt->source=std::move(source); return finish(std::move(*lineArt)); }
        if (kind==ContentKind::LineArt) m_reader.fail(IiscErrorCode::InvalidData,"line art content requires a line art layer role");
        if (normalMap) { normalMap->properties=std::move(properties); normalMap->source=std::move(source); return finish(std::move(*normalMap)); }
        if (kind==ContentKind::NormalMap) m_reader.fail(IiscErrorCode::InvalidData,"normalMap content requires a normalMap layer role");
        if (shuffle) { shuffle->properties=std::move(properties); shuffle->source=std::move(source); return finish(std::move(*shuffle)); }
        if (kind==ContentKind::Shuffle) m_reader.fail(IiscErrorCode::InvalidData,"shuffle content requires a shuffle layer role");
        if (tile) { tile->properties=std::move(properties); tile->source=std::move(source); return finish(std::move(*tile)); }
        if (kind==ContentKind::Tile) m_reader.fail(IiscErrorCode::InvalidData,"tile content requires a tile layer role");
        if (ipAdapter) { ipAdapter->properties=std::move(properties); ipAdapter->source=std::move(source); return finish(std::move(*ipAdapter)); }
        if (kind==ContentKind::IpAdapter) m_reader.fail(IiscErrorCode::InvalidData,"embedding content requires an IP-Adapter role");
        if (reference) { reference->properties=std::move(properties); reference->source=std::move(source); return finish(std::move(*reference)); }
        if (kind==ContentKind::Reference) m_reader.fail(IiscErrorCode::InvalidData,"reference content requires a reference layer role");
        if (depth) { depth->properties=std::move(properties); depth->source=std::move(source); return finish(std::move(*depth)); }
        if (kind==ContentKind::Depth) m_reader.fail(IiscErrorCode::InvalidData,"depth content requires a depth layer role");
        if (pose) { pose->properties=std::move(properties); pose->source=std::move(source); return finish(std::move(*pose)); }
        if (kind==ContentKind::Pose) m_reader.fail(IiscErrorCode::InvalidData,"pose content requires a pose layer role");
        if (semantic) {
            semantic->properties = std::move(properties); semantic->source = std::move(source);
            return finish(std::move(*semantic));
        }
        if (kind == ContentKind::Raster) {
            auto layer=makeBitmapLayer(std::move(properties), std::move(source));
            if (auto *video=std::get_if<DynamicBitmapLayer>(&layer)) {
                video->originalFrames=std::move(originals);video->sourceFootage=std::move(sourceFootage);
            }
            return finish(std::move(layer));
        }
        return finish(makeVectorLayer(std::move(properties), std::move(source)));
    }

    ByteReader &m_reader;
    const SerializationLimits &m_limits;
    bool m_workingFile = false;
    const detail::WorkingRasterReader *m_rasterReader = nullptr;
    LimitTotals m_totals;
    std::uint64_t m_sequenceMediaBytes = 0;
    std::vector<PendingKeyframe> m_pendingKeyframes;
};

} // namespace

std::vector<std::uint8_t> detail::encodeHistoryAsset(const Asset &asset)
{
    ByteWriter writer;
    writeAsset(writer,asset,{CurrentFormatMajor,CurrentFormatMinor},true,false);
    return writer.takeBytes();
}

detail::HistoryAssetDecodeResult detail::decodeHistoryAsset(std::span<const std::uint8_t> bytes)
{
    try {
        ByteReader reader(bytes); SerializationLimits limits;
        DocumentReader document(reader,limits);
        auto asset=document.readAsset({CurrentFormatMajor,CurrentFormatMinor});
        if (!reader.empty()) reader.fail(IiscErrorCode::TrailingData,"history asset has trailing bytes");
        return {std::move(asset),{}};
    } catch (const DecodeFailure &failure) {
        return {{},makeError(failure.code,failure.offset,failure.what())};
    }
}

detail::WorkingResourceResult detail::workingResourceTotals(const Document &document,
                                                              SerializationLimits limits)
{
    limits.maximumTotalRasterPixels = std::min(limits.maximumTotalRasterPixels,
                                               limits.maximumContainerBytes / 4);
    LimitTotals totals;
    auto error = checkDocumentLimits(document, limits, &totals);
    if (error.code != IiscErrorCode::None) return {{}, std::move(error)};
    const auto authorshipBytes = document.formatVersion.minor >= 5
        ? authorshipDump(document.authorship).size() : 0;
    return {{totals.rasterPixels, totals.rasterChunks, totals.stringBytes, authorshipBytes}, {}};
}

std::vector<std::uint8_t> detail::encodeWorkingAuthorship(const std::string &json)
{
    ByteWriter writer;
    writer.writeString(json);
    return writer.takeBytes();
}

std::vector<std::uint8_t> detail::encodeWorkingHeader(const Document &document,
                                                       std::optional<CanvasRegion> canvas)
{
    ByteWriter writer;
    writeDocumentHeader(writer, document, true, canvas);
    return writer.takeBytes();
}

std::vector<std::uint8_t> detail::encodeWorkingChunkDescriptor(
    std::string_view assetId, std::span<const CanvasOrigin> chunks, int chunkSize)
{
    ByteWriter writer;
    writer.writeU8(2);
    writer.writeString(std::string(assetId));
    writer.writeU32(static_cast<std::uint32_t>(chunks.size()));
    const auto pixels = std::uint64_t(chunkSize) * chunkSize;
    for (const auto chunk : chunks) {
        writer.writeI32(chunk.x); writer.writeI32(chunk.y);
        writer.writeI32(chunkSize); writer.writeI32(chunkSize);
        writer.writeU64(pixels);
        writer.writeU8(static_cast<std::uint8_t>(RasterEncoding::RawArgb32));
        writer.writeU64(pixels * 4);
    }
    return writer.takeBytes();
}

bool detail::workingAssetUnchanged(const Asset &asset, const Document *previous)
{
    return unchangedAsset(asset, previous);
}

detail::RecordEncodeResult detail::encodeDocumentRecords(
    const Document &document, const Document *previous, SerializationLimits limits, bool separateRasters,
    std::string_view forceAsset, const FormatVersion *previousFormat)
{
    const ValidationResult validation = validate(document);
    if (!validation.ok()) {
        return {{}, makeError(IiscErrorCode::InvalidDocument, 0,
                             validation.issues.front().path + ": "
                                 + validation.issues.front().message)};
    }
    // Working files deliberately do not RLE-compress pixels.
    limits.maximumTotalRasterPixels = std::min(limits.maximumTotalRasterPixels,
                                                limits.maximumContainerBytes / 4);
    if (IiscError error = checkDocumentLimits(document, limits);
        error.code != IiscErrorCode::None) {
        return {{}, std::move(error)};
    }
    RecordEncodeResult result;
    ByteWriter writer;
    try {
        writePayload(writer, document, &result.records, previous, separateRasters, forceAsset, nullptr, false,
                     limits, previousFormat);
    } catch (const DecodeFailure &failure) {
        return {{}, makeError(failure.code, failure.offset, failure.what())};
    } catch (const std::bad_alloc &) {
        return {{}, makeError(IiscErrorCode::LimitExceeded, 0, "insufficient memory for document records")};
    }
    return result;
}

IiscDecodeResult detail::decodeDocumentRecords(
    const std::vector<DocumentRecord> &records, SerializationLimits limits,
    const WorkingRasterReader &rasterReader)
{
    if (rasterReader)
        limits.maximumTotalRasterPixels = std::min(limits.maximumTotalRasterPixels,
                                                   limits.maximumContainerBytes / 4);
    try {
        const auto invalid = [](const char *message) {
            throw DecodeFailure(IiscErrorCode::InvalidData, 0, message);
        };
        if (records.size() < 3
            || records.size() > static_cast<std::uint64_t>(limits.maximumAssets)
                                  + limits.maximumLayers + limits.maximumAudioAssets
                                  + limits.maximumAudioTracks + limits.maximumArtboards
                                  + limits.maximumTimelineMediaAssets + 12) {
            invalid("working-file record count is invalid");
        }
        if (!records.front().data || records.front().data->size()<4)
            invalid("working-file header is truncated");
        ByteReader headerBytes(*records.front().data);
        const FormatVersion storedVersion{headerBytes.readU16(),headerBytes.readU16()};
        std::size_t assetCount = 0;
        std::size_t layerCount = 0;
        std::size_t audioAssetCount = 0;
        std::size_t audioTrackCount = 0;
        bool sawLayerCount = false;
        bool sawMetadata = false;
        bool sawAudioAssetCount = false;
        bool sawAudioTrackCount = false;
        bool sawAuthorship = false;
        bool sawArtboardCount = false;
        bool sawPublicationMetadata = false;
        bool sawSelectionLayerRelations = false;
        bool sawSequenceProject = false;
        bool sawSequenceMediaCount = false;
        std::size_t sequenceMediaCount = 0;
        std::size_t artboardCount = 0;
        ByteWriter writer;
        std::uint64_t total = IiscHeaderSize - 4;
        for (std::size_t index = 0; index < records.size(); ++index) {
            const DocumentRecord &record = records[index];
            if (index > 0 && static_cast<int>(record.kind)
                                 < static_cast<int>(records[index - 1].kind)) {
                invalid("working-file record kinds are not in canonical order");
            }
            bool valid = false;
            switch (record.kind) {
            case RecordKind::Header:
                valid = index == 0 && record.id.empty() && record.position == 0;
                break;
            case RecordKind::Asset:
                valid = index > 0 && !sawLayerCount && record.position == assetCount++;
                break;
            case RecordKind::LayerCount:
                valid = index > 0 && !sawLayerCount && record.id.empty() && record.position == 0;
                sawLayerCount = true;
                break;
            case RecordKind::Layer:
                valid = sawLayerCount && !sawMetadata && record.position == layerCount++;
                break;
            case RecordKind::Metadata:
                valid = sawLayerCount && !sawMetadata
                    && record.id.empty() && record.position == 0;
                sawMetadata = true;
                break;
            case RecordKind::AudioAssetCount:
                valid = sawMetadata && !sawAudioAssetCount
                    && record.id.empty() && record.position == 0;
                sawAudioAssetCount = true;
                break;
            case RecordKind::AudioAsset:
                valid = sawAudioAssetCount && !sawAudioTrackCount
                    && record.position == audioAssetCount++;
                break;
            case RecordKind::AudioTrackCount:
                valid = sawAudioAssetCount && !sawAudioTrackCount
                    && record.id.empty() && record.position == 0;
                sawAudioTrackCount = true;
                break;
            case RecordKind::AudioTrack:
                valid = sawAudioTrackCount && record.position == audioTrackCount++;
                break;
            case RecordKind::Authorship:
                valid = sawAudioTrackCount && !sawAuthorship && record.id.empty() && record.position == 0;
                sawAuthorship = true;
                break;
            case RecordKind::ArtboardCount:
                valid = sawAuthorship && !sawArtboardCount && record.id.empty() && record.position == 0;
                sawArtboardCount = true;
                break;
            case RecordKind::Artboard:
                valid = sawArtboardCount && record.position == artboardCount++;
                break;
            case RecordKind::PublicationMetadata:
                valid = sawArtboardCount && !sawPublicationMetadata && record.id.empty() && record.position==0;
                sawPublicationMetadata = true;
                break;
            case RecordKind::SelectionLayerRelations:
                valid = sawPublicationMetadata && !sawSelectionLayerRelations && record.id.empty() && record.position==0;
                sawSelectionLayerRelations = true;
                break;
            case RecordKind::SequenceProject:
                valid = sawSelectionLayerRelations && !sawSequenceProject && record.id.empty() && record.position == 0;
                sawSequenceProject = true;
                break;
            case RecordKind::SequenceMediaCount:
                valid = sawSequenceProject && !sawSequenceMediaCount && record.id.empty() && record.position == 0;
                sawSequenceMediaCount = true;
                break;
            case RecordKind::SequenceMedia:
                valid = sawSequenceMediaCount && !record.id.empty() && record.position == sequenceMediaCount++;
                break;
            }
            if (!valid || !record.data) {
                invalid("working-file record layout is invalid");
            }
            if (!addWithin(total, record.data->size(), limits.maximumContainerBytes)) {
                throw DecodeFailure(IiscErrorCode::LimitExceeded, 0,
                                    "working-file payload exceeds the configured byte limit");
            }
            writer.writeBytes(*record.data);
            // Model 1.26 added a shape-presence byte to vector assets. A format
            // upgrade can retain a checksum-verified pre-1.26 working record
            // byte-for-byte. Its independent record boundary identifies the
            // legacy no-shape representation; the concatenated decode stream
            // receives the equivalent explicit false flag in memory only.
            if (storedVersion.major==CurrentFormatMajor && storedVersion.minor>=26 &&
                storedVersion.minor<=CurrentFormatMinor && record.kind==RecordKind::Asset &&
                !record.data->empty() && record.data->front()==1) {
                try {
                    ByteReader probe(*record.data);
                    DocumentReader legacy(probe,limits,true);
                    const auto asset=legacy.readAsset({CurrentFormatMajor,25});
                    if (std::holds_alternative<VectorAsset>(asset) && probe.empty()) {
                        if (!addWithin(total,1,limits.maximumContainerBytes))
                            throw DecodeFailure(IiscErrorCode::LimitExceeded,0,"working-file payload exceeds the configured byte limit");
                        writer.writeU8(0);
                    }
                } catch (const DecodeFailure &failure) {
                    if (failure.code==IiscErrorCode::LimitExceeded) throw;
                    // Let the normal decoder diagnose malformed modern data.
                }
            }
        }
        if (records.front().kind != RecordKind::Header
            || !sawMetadata || !sawLayerCount) {
            invalid("working-file singleton records are missing");
        }
        ByteReader bytes(writer.bytes());
        const FormatVersion version{bytes.readU16(), bytes.readU16()};
        if (version.major != CurrentFormatMajor || version.minor > CurrentFormatMinor) {
            throw DecodeFailure(IiscErrorCode::UnsupportedVersion, 0,
                                "working-file document version is not supported");
        }
        if ((version.minor >= 4) != (sawAudioAssetCount && sawAudioTrackCount)
            || (version.minor < 4 && (sawAudioAssetCount || sawAudioTrackCount))) {
            invalid("working-file audio records do not match the document version");
        }
        if ((version.minor >= 5) != sawAuthorship) {
            invalid("working-file authorship record does not match the document version");
        }
        if ((version.minor >= 18) != sawArtboardCount)
            invalid("working-file artboard records do not match the document version");
        if ((version.minor >= 22) != sawPublicationMetadata)
            invalid("working-file publication metadata does not match the document version");
        if ((version.minor >= 24) != sawSelectionLayerRelations)
            invalid("working-file relationships do not match the document version");
        if ((version.minor >= 28) != (sawSequenceProject && sawSequenceMediaCount) ||
            (version.minor < 28 && (sawSequenceProject || sawSequenceMediaCount)))
            invalid("working-file sequence records do not match the document version");
        const auto storedChunkSize = bytes.readI32();
        DocumentReader reader(bytes, limits, true, rasterReader ? &rasterReader : nullptr);
        Document document = reader.read(version);
        if (document.canvasMode == CanvasMode::Infinite
            && document.infiniteCanvas.chunkSize != storedChunkSize) {
            invalid("working-file chunk size does not match its canvas geometry");
        }
        document.infiniteCanvas.chunkSize = storedChunkSize;
        if (!bytes.empty() || document.assets.size() != assetCount
            || document.layers.size() != layerCount
            || document.audioAssets.size() != audioAssetCount
            || document.audioTracks.size() != audioTrackCount) {
            invalid("working-file records do not match the document counts");
        }
        if (document.artboards.size() != artboardCount)
            invalid("working-file artboard count does not match the payload");
        if (document.sequenceMedia.size() != sequenceMediaCount)
            invalid("working-file sequence media count does not match the payload");
        for (const DocumentRecord &record : records) {
            if (record.kind == RecordKind::Artboard && record.id != document.artboards[record.position].id)
                invalid("working-file artboard identity does not match its payload");
            if (record.kind == RecordKind::Asset
                && record.id != assetId(document.assets[record.position])) {
                invalid("working-file asset identity does not match its payload");
            }
            if (record.kind == RecordKind::Layer
                && record.id != layerProperties(document.layers[record.position]).id) {
                invalid("working-file layer identity does not match its payload");
            }
            if (record.kind == RecordKind::AudioAsset
                && record.id != document.audioAssets[record.position].id) {
                invalid("working-file audio asset identity does not match its payload");
            }
            if (record.kind == RecordKind::AudioTrack
                && record.id != document.audioTracks[record.position].id) {
                invalid("working-file audio track identity does not match its payload");
            }
            if (record.kind == RecordKind::SequenceMedia &&
                record.id != document.sequenceMedia[record.position].id)
                invalid("working-file sequence media identity does not match its payload");
        }
        const ValidationResult validation = validate(document);
        if (!validation.ok()) {
            throw DecodeFailure(IiscErrorCode::InvalidData, 0,
                                validation.issues.front().path + ": "
                                    + validation.issues.front().message);
        }
        if (auto error = checkDocumentLimits(document, limits); error.code != IiscErrorCode::None)
            throw DecodeFailure(error.code, 0, error.message);
        return {std::move(document), {}};
    } catch (const DecodeFailure &failure) {
        return {{}, makeError(failure.code, failure.offset, failure.what())};
    }
}

IiscEncodeResult encodeIisc(const Document &document, SerializationLimits limits)
{
    const ValidationResult validation = validate(document);
    if (!validation.ok()) {
        return {{}, makeError(IiscErrorCode::InvalidDocument,
                              0,
                              validation.issues.front().path + ": "
                                  + validation.issues.front().message)};
    }
    if (IiscError error = checkDocumentLimits(document, limits);
        error.code != IiscErrorCode::None) {
        return {{}, std::move(error)};
    }

    ByteWriter payloadWriter;
    try {
        writePayload(payloadWriter, document, nullptr, nullptr, false, {}, nullptr, false, limits);
    } catch (const DecodeFailure &failure) {
        return {{}, makeError(failure.code, failure.offset, failure.what())};
    } catch (const std::bad_alloc &) {
        return {{}, makeError(IiscErrorCode::LimitExceeded, 0, "insufficient memory for document encoding")};
    }
    std::vector<std::uint8_t> payload = payloadWriter.takeBytes();
    if (payload.size() > std::numeric_limits<std::uint64_t>::max() - IiscHeaderSize
        || payload.size() + IiscHeaderSize > limits.maximumContainerBytes) {
        return {{}, makeError(IiscErrorCode::LimitExceeded,
                              0,
                              "encoded container exceeds the configured byte limit")};
    }

    ByteWriter container;
    container.writeBytes(ContainerMagic);
    container.writeU16(document.formatVersion.major);
    container.writeU16(document.formatVersion.minor);
    container.writeU32(ContainerFlags);
    container.writeU64(payload.size());
    container.writeU32(crc32(payload));
    container.writeU32(ContainerReserved);
    container.writeBytes(payload);
    return {container.takeBytes(), {}};
}

IiscDecodeResult decodeIisc(std::span<const std::uint8_t> bytes,
                            SerializationLimits limits)
{
    if (bytes.size() > limits.maximumContainerBytes) {
        return {{}, makeError(IiscErrorCode::LimitExceeded,
                              0,
                              "container exceeds the configured byte limit")};
    }

    try {
        ByteReader container(bytes);
        const std::span<const std::uint8_t> magic = container.readBytes(ContainerMagic.size());
        if (!std::equal(magic.begin(), magic.end(), ContainerMagic.begin())) {
            container.fail(IiscErrorCode::InvalidHeader, "container magic is not .iisc");
        }

        const FormatVersion version{container.readU16(), container.readU16()};
        const std::uint32_t flags = container.readU32();
        const std::uint64_t payloadSize = container.readU64();
        const std::uint32_t expectedChecksum = container.readU32();
        const std::uint32_t reserved = container.readU32();
        if (version.major != CurrentFormatMajor || version.minor > CurrentFormatMinor) {
            container.fail(IiscErrorCode::UnsupportedVersion,
                           "container version is newer than this reader");
        }
        if (flags != ContainerFlags || reserved != ContainerReserved) {
            container.fail(IiscErrorCode::InvalidHeader,
                           "container header flags or reserved bytes are not canonical");
        }
        if (payloadSize > container.remaining()) {
            container.fail(IiscErrorCode::TruncatedData,
                           "declared payload extends beyond the container");
        }
        if (payloadSize < container.remaining()) {
            container.fail(IiscErrorCode::TrailingData,
                           "container has bytes after its declared payload");
        }

        const std::uint64_t payloadOffset = container.offset();
        const std::span<const std::uint8_t> payload = container.readBytes(payloadSize);
        if (crc32(payload) != expectedChecksum) {
            throw DecodeFailure(IiscErrorCode::ChecksumMismatch,
                                payloadOffset,
                                "container payload checksum does not match");
        }

        ByteReader payloadReader(payload, payloadOffset);
        DocumentReader reader(payloadReader, limits);
        Document document = reader.read(version);
        if (!payloadReader.empty()) {
            payloadReader.fail(IiscErrorCode::TrailingData,
                               "payload has unconsumed canonical data");
        }
        const ValidationResult validation = validate(document);
        if (!validation.ok()) {
            payloadReader.fail(IiscErrorCode::InvalidData,
                               validation.issues.front().path + ": "
                                   + validation.issues.front().message);
        }
        if (auto error = checkDocumentLimits(document, limits); error.code != IiscErrorCode::None)
            payloadReader.fail(error.code, error.message);
        return {std::move(document), {}};
    } catch (const DecodeFailure &failure) {
        return {{}, makeError(failure.code, failure.offset, failure.what())};
    }
}

#include "Serialization/IiscEdit_p.hpp"

} // namespace iiSharedCanvas
