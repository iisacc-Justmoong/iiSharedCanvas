#pragma once

#define IISHAREDCANVAS_TEXT_LAYER_API 1

#include "iiSharedCanvas/Export.h"
#include "Document/Attribution.h"
#include "Metadata/StableDiffusionMetadata.h"
#include "Metadata/PublicationMetadata.h"
#include "Document/LayerAppearance.h"
#include "Document/ColorEncoding.h"
#include "Document/DocumentNote.h"
#include "Document/DocumentCount.h"
#include "Document/SelectionLayerRelations.h"
#include "Timeline/TimelineProject.h"
#include "ControlNet/SemanticSegment.h"
#include "ControlNet/Pose.h"
#include "ControlNet/Depth.h"
#include "ControlNet/IpAdapter.h"
#include "ControlNet/Reference.h"
#include "ControlNet/Tile.h"
#include "ControlNet/Shuffle.h"
#include "ControlNet/NormalMap.h"
#include "ControlNet/LineArt.h"
#include "ControlNet/Canny.h"
#include "ControlNet/Mlsd.h"
#include "ControlNet/Scribble.h"

#include <Core/RasterBlendMode.h>
#include <Layer/RasterLayer.h>
#include <Transform/Transform.h>

#include <concepts>
#include <type_traits>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>
#include <utility>

namespace iiSharedCanvas {

inline constexpr std::uint16_t CurrentFormatMajor = 1;
inline constexpr std::uint16_t CurrentFormatMinor = 50;

using FrameIndex = std::uint32_t;

struct FormatVersion {
    std::uint16_t major = CurrentFormatMajor;
    std::uint16_t minor = CurrentFormatMinor;
};

struct CanvasExtent {
    std::int32_t width = 0;
    std::int32_t height = 0;
    bool operator==(const CanvasExtent &) const = default;
};

struct CanvasOrigin {
    std::int32_t x = 0;
    std::int32_t y = 0;
    bool operator==(const CanvasOrigin &) const = default;
};

struct CanvasRegion {
    CanvasOrigin origin;
    CanvasExtent extent;
    bool operator==(const CanvasRegion &) const = default;
};

// Editable local rectangle mapped to document space. The containing artboard's
// integer region encloses all four transformed corners. The transform must be
// finite and invertible; no external resources or shared mutable state are held.
struct ArtboardGeometry {
    CanvasExtent extent;
    AffineTransform transform;
    bool operator==(const ArtboardGeometry &other) const noexcept {
        const auto &a=transform, &b=other.transform;
        return extent==other.extent && a.m11==b.m11 && a.m12==b.m12 &&
            a.m21==b.m21 && a.m22==b.m22 && a.translationX==b.translationX &&
            a.translationY==b.translationY;
    }
};

// Independent, non-nesting canvas group. Owned layer transforms are local to
// geometry's rectangle, or to region.origin when geometry is absent.
struct Artboard {
    std::string id;
    std::string name;
    CanvasRegion region;
    std::uint32_t backgroundArgb = 0xffffffffU; // Zero alpha is transparent.
    bool visible = true;
    std::optional<ArtboardGeometry> geometry;
    bool operator==(const Artboard &) const = default;
};

enum class CanvasMode : std::uint8_t {
    Finite,
    Infinite,
};

struct InfiniteCanvas {
    CanvasOrigin origin;
    std::int32_t chunkSize = 256;
};

struct FrameRate {
    std::uint32_t numerator = 24;
    std::uint32_t denominator = 1;
};

// Exact pixel width divided by pixel height. Both components must be positive;
// consumers retain the original rational rather than rounding to floating point.
struct DocumentPixelAspectRatio {
    std::uint32_t numerator = 1;
    std::uint32_t denominator = 1;
    bool operator==(const DocumentPixelAspectRatio &) const = default;
};

struct Timeline {
    FrameRate frameRate;
    FrameIndex frameCount = 1;
};

struct Point {
    double x = 0.0;
    double y = 0.0;
    friend bool operator==(const Point &, const Point &) = default;
};

struct MoveTo { Point point; };
struct LineTo { Point point; };
struct QuadraticTo { Point control; Point end; };
struct CubicTo { Point control1; Point control2; Point end; };
struct ClosePath {};
using PathCommand = std::variant<MoveTo, LineTo, QuadraticTo, CubicTo, ClosePath>;

struct SolidPaint {
    std::uint32_t argb = 0xff000000U;
};

struct StrokeStyle {
    SolidPaint paint;
    double width = 1.0;
};

struct VectorPath {
    std::vector<PathCommand> commands;
    std::optional<SolidPaint> fill;
    std::optional<StrokeStyle> stroke;
};

// The document owns the original text and the caller-rendered bitmap together.
// Font discovery and redraw are injected by the application; the document
// never opens fonts or changes the supplied preview implicitly.
struct TextRasterSource final {
    std::string text,fontFamily;
    double fontSize=0;
    std::uint32_t argb=0xff000000U;
    bool operator==(const TextRasterSource&) const = default;
};

struct RasterAsset {
    std::string id;
    RasterLayer pixels;
    // Optional immutable 3D source archive paired with these preview pixels.
    // The bytes are document-owned, never a path or an implicit file handle.
    // An absent archive is an ordinary editable raster. Format 1.34 is required.
    std::shared_ptr<const std::vector<std::uint8_t>> scene3D;
    // Optional immutable native channels and their synchronized RGB preview.
    // The document encoding supplies mode, precision and profile identities.
    std::shared_ptr<const NativeRasterColor> nativeColor;
    // Optional high-precision luminance-mask coverage and its exact preview.
    // This representation is independent of the document's color encoding.
    std::shared_ptr<const NativeMaskCoverage> nativeMask;
    // A non-null source marks an immutable rendered text preview. Format 1.50
    // is required; pixel edits must rasterize or replace the source and its
    // preview together in one externally orchestrated transaction.
    std::shared_ptr<const TextRasterSource> textSource;
};

// Editable fill content uses layer-local coordinates and a finite extent. A
// pattern refers only to a RasterAsset owned by this same document.
enum class FillLayerKind : std::uint8_t { Solid, LinearGradient, RadialGradient, Pattern };
enum class FillGradientSpread : std::uint8_t { Pad, Repeat };
struct FillGradientStop {
    double position = 0;
    std::uint32_t argb = 0xff000000U;
    bool operator==(const FillGradientStop &) const = default;
};
struct FillLayerContent {
    std::string id;
    CanvasExtent extent;
    FillLayerKind kind = FillLayerKind::Solid;
    std::uint32_t color = 0xff000000U;
    Point start{}, end{1, 0};
    FillGradientSpread spread = FillGradientSpread::Pad;
    std::vector<FillGradientStop> stops;
    std::string patternAssetId;
    // Pattern origin in layer-local pixels; repetitions are anchored here.
    Point patternOrigin{};
    bool operator==(const FillLayerContent &) const = default;
};

// An adjustment is applied to the already composited backdrop in the current
// group, covered by this finite layer-local extent and its layer masks.
struct AdjustmentLayerContent {
    std::string id;
    CanvasExtent extent;
    ColorAdjustment adjustment;
    bool operator==(const AdjustmentLayerContent &) const = default;
};

// An independently owned, complete IISC document and its selected frame.
// Multiple layers can refer to this single internal asset by id; no file path
// or lifetime of the document from which it was copied is retained.
struct LinkedCanvasAsset {
    std::string id;
    std::vector<std::uint8_t> document;
    FrameIndex frame = 0;
    bool operator==(const LinkedCanvasAsset &) const = default;
};

struct RasterChunk {
    std::int32_t column = 0;
    std::int32_t row = 0;
    RasterLayer pixels;
};

struct ChunkedRasterAsset {
    std::string id;
    std::vector<RasterChunk> chunks;
};

// Postorder expression nodes preserve the original path controls and each
// affine transform without evaluating or rounding their intersections. Binary
// nodes combine filled regions; Transform nodes apply one recorded transform.
enum class ShapeExpressionKind : std::uint8_t { Path, Transform, Union, Subtract, Intersect, ExclusiveOr };
struct ShapeExpressionNode {
    ShapeExpressionKind kind = ShapeExpressionKind::Path;
    std::uint32_t first = 0, second = 0;
    AffineTransform transform;
};
// The root identifies an owned expression tree; paths live in VectorAsset and
// remain independently editable. The color is the resulting region's fill.
struct ShapeExpression {
    std::vector<ShapeExpressionNode> nodes;
    std::uint32_t root = 0;
    std::uint32_t color = 0xff000000U;
};
struct VectorAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<VectorPath> paths;
    std::optional<ShapeExpression> shape;
};

// Self-contained constant-rate display frames; no external decoder is needed to render.
struct VideoAsset {
    std::string id;
    FrameRate frameRate;
    std::vector<RasterLayer> frames;
};

struct PoseAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<PosePerson> people;
};

struct DepthAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<double> values; // Row-major normalized proximity, [0,1], zero = empty.
};

struct LineArtAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<double> coverage; // Row-major [0,1]: white background to full black ink.
};

struct CannyAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<std::uint8_t> mask; // Binary edge field: 0 background, 1 edge.
};

struct ScribbleAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<std::uint8_t> mask; // Binary stroke field: 0 background, 1 stroke.
};

struct MlsdAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<MlsdSegment> segments; // Editable straight-line geometry, not a baked mask.
};

struct NormalMapAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<NormalMapSample> samples; // Row-major native signed XYZ unit normals.
};

struct ShuffleAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<ShuffleColor> colors; // Row-major prepared RGB conditioning image.
};

struct TileAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<TileColor> colors; // Row-major prepared RGB conditioning image.
};

struct ReferenceAsset {
    std::string id;
    CanvasExtent viewport;
    std::vector<ReferenceColor> colors; // Row-major prepared RGB conditioning image.
};

struct IpAdapterAsset {
    std::string id;
    IpAdapterEmbeddingDescriptor descriptor;
    IpAdapterTensor conditional;
    std::optional<IpAdapterTensor> unconditional; // Absence is explicit; never infer zeros.
    bool operator==(const IpAdapterAsset &) const = default;
};

using Asset = std::variant<RasterAsset, VectorAsset, ChunkedRasterAsset, VideoAsset, PoseAsset, DepthAsset, LineArtAsset, CannyAsset, ScribbleAsset, MlsdAsset, NormalMapAsset, ShuffleAsset, TileAsset, ReferenceAsset, IpAdapterAsset, LinkedCanvasAsset, FillLayerContent, AdjustmentLayerContent>;

enum class ContentKind {
    Raster,
    Vector,
    Video,
    Pose,
    Depth,
    LineArt,
    Canny,
    Scribble,
    Mlsd,
    NormalMap,
    Shuffle,
    Tile,
    Reference,
    IpAdapter,
};

// Four visual content identities. Nonspatial conditioning is a separate role.
enum class LayerTiming : std::uint8_t { Static, Dynamic };
enum class LayerRepresentation : std::uint8_t { Bitmap, Vector, Embedding };
enum class LayerKind : std::uint8_t {
    StaticBitmap,
    StaticVector,
    DynamicBitmap,
    DynamicVector,
};

struct StaticSource {
    std::string assetId;
};

struct Keyframe {
    std::string layerId;
    std::string assetId;
};

struct Frame {
    FrameIndex index = 0;
    std::vector<Keyframe> keyframes;
};

struct KeyframedSource {
    std::vector<FrameIndex> frameIndices;
};

using LayerSource = std::variant<StaticSource, KeyframedSource>;

// Distinct content types; their common source bases only expose reference/index
// storage. A static content cannot be constructed from a dynamic source.
struct StaticBitmapContent : StaticSource {
    StaticBitmapContent(std::string id = {}) : StaticSource{std::move(id)} {}
    template<class Source> requires std::same_as<std::remove_cvref_t<Source>, StaticSource>
    StaticBitmapContent(Source &&value) : StaticSource{std::forward<Source>(value)} {}
};
struct StaticVectorContent : StaticSource {
    StaticVectorContent(std::string id = {}) : StaticSource{std::move(id)} {}
    template<class Source> requires std::same_as<std::remove_cvref_t<Source>, StaticSource>
    StaticVectorContent(Source &&value) : StaticSource{std::forward<Source>(value)} {}
};
struct DynamicBitmapContent : KeyframedSource {
    DynamicBitmapContent() = default;
    template<class Source> requires std::same_as<std::remove_cvref_t<Source>, KeyframedSource>
    DynamicBitmapContent(Source &&value) : KeyframedSource{std::forward<Source>(value)} {}
};
struct DynamicVectorContent : KeyframedSource {
    DynamicVectorContent() = default;
    template<class Source> requires std::same_as<std::remove_cvref_t<Source>, KeyframedSource>
    DynamicVectorContent(Source &&value) : KeyframedSource{std::forward<Source>(value)} {}
};

struct LayerFrameRange {
    FrameIndex firstFrame = 0;
    FrameIndex lastFrame = 0;

    friend constexpr bool operator==(const LayerFrameRange &,
                                     const LayerFrameRange &) = default;
};

enum class MotionInterpolation : std::uint8_t { Hold, Linear, SmoothStep };

struct MotionValue {
    Point position;
    Point scale{1.0, 1.0};
    Point anchor;
    double rotationDegrees = 0.0; // Unwrapped; 0 -> 720 performs two revolutions.
    double opacity = 1.0; // Multiplies the layer's base opacity.
    friend bool operator==(const MotionValue &, const MotionValue &) = default;
};

struct MotionKeyframe {
    FrameIndex frame = 0; // Absolute document frame.
    MotionValue value;
    MotionInterpolation interpolation = MotionInterpolation::Linear; // Outgoing segment.
    friend bool operator==(const MotionKeyframe &, const MotionKeyframe &) = default;
};

struct LayerProperties {
    std::string id;
    std::string name;
    bool visible = true;
    double opacity = 1.0;
    AffineTransform transform;
    RasterBlendMode blendMode = RasterBlendMode::SourceOver;
    std::optional<LayerFrameRange> frameRange;
    std::vector<MotionKeyframe> motion; // Empty preserves the static layer properties.
    std::optional<std::string> artboardId; // Absence means unclipped world-space artwork.
    LayerAppearance appearance;
};

struct StaticBitmapLayer {
    LayerProperties properties;
    StaticBitmapContent content;
};

struct StaticVectorLayer {
    LayerProperties properties;
    StaticVectorContent content;
};

// An immutable original raster held from this exposure offset until the next
// entry. The document owns the referenced raster or sparse raster asset; an
// empty collection means the layer predates, or does not use, this contract.
struct DynamicVideoOriginal {
    FrameIndex offset=0;
    std::string assetId;
    friend bool operator==(const DynamicVideoOriginal&,const DynamicVideoOriginal&)=default;
};
// Complete replacement footage, including frames not sampled at the current
// document rate. Each ID refers to a document-owned raster; ordered IDs and
// source rate retain the original sequence independently of exposure edits.
struct DynamicVideoFootage {
    FrameRate frameRate;
    std::vector<std::string> frames;
    bool operator==(const DynamicVideoFootage& other) const noexcept {
        return frameRate.numerator==other.frameRate.numerator && frameRate.denominator==other.frameRate.denominator &&
            frames==other.frames;
    }
};
struct DynamicBitmapLayer {
    LayerProperties properties;
    DynamicBitmapContent content;
    std::vector<DynamicVideoOriginal> originalFrames;
    std::optional<DynamicVideoFootage> sourceFootage;
};

struct DynamicVectorLayer {
    LayerProperties properties;
    DynamicVectorContent content;
};

enum class VideoEndBehavior : std::uint8_t { Transparent, Hold };

// One independently edited display frame. The offset is relative to the
// layer's exposure start, and the referenced raster is document-owned.
struct VideoFrameOverride {
    FrameIndex offset=0;
    std::string assetId;
    friend bool operator==(const VideoFrameOverride&,const VideoFrameOverride&)=default;
};
struct VideoPlayback {
    FrameIndex sourceInFrame = 0;
    std::optional<FrameIndex> sourceOutFrame; // Exclusive; absent means the asset end.
    VideoEndBehavior endBehavior = VideoEndBehavior::Transparent;
    // Empty preserves rational source-rate sampling. Otherwise each entry is
    // an owned source-frame index or a transparent frame, beginning at the
    // layer's exposure start; the referenced VideoAsset remains unchanged.
    std::vector<std::optional<FrameIndex>> frameMap;
    // Strictly ascending exposure offsets. Multiple frames may share an
    // immutable original override until a later edit detaches it.
    std::vector<VideoFrameOverride> editedFrames;
    friend bool operator==(const VideoPlayback &, const VideoPlayback &) = default;
};

struct VideoLayer {
    LayerProperties properties;
    LayerSource source; // Must be a StaticSource referring to one VideoAsset.
    VideoPlayback playback; // Starts at frameRange.firstFrame, or zero when absent.
};

// Conditioning role is orthogonal to timing/representation. Includes IP-Adapter
// attention conditioning; it does not imply the ControlNet network architecture.
enum class LayerRole : std::uint8_t { Artwork, ControlNet };
enum class ControlNetKind : std::uint8_t { SemanticSegment, Pose, Depth, LineArt, Canny, Scribble, Mlsd, NormalMap, Shuffle, Tile, Reference, IpAdapter };

struct SemanticSegmentLayer {
    LayerProperties properties;
    LayerSource source; // RasterAsset identity mask, static or frame-selected.
    ControlNetSettings control;
    SemanticSegmentation segmentation;
};

struct PoseLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed PoseAsset, with editable vector anchors.
    ControlNetSettings control;
};

struct DepthLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense DepthAsset.
    ControlNetSettings control;
};

struct LineArtLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense LineArtAsset.
    ControlNetSettings control;
};

struct CannyLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed CannyAsset.
    ControlNetSettings control;
};

struct ScribbleLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed ScribbleAsset.
    ControlNetSettings control;
};

struct MlsdLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed MlsdAsset geometry.
    ControlNetSettings control;
};

struct NormalMapLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense NormalMapAsset.
    ControlNetSettings control;
};

struct ShuffleLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense ShuffleAsset.
    ControlNetSettings control;
};

struct TileLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense TileAsset.
    ControlNetSettings control;
};

struct ReferenceLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed dense ReferenceAsset.
    ControlNetSettings control;
    ReferenceSettings reference;
};

struct IpAdapterLayer {
    LayerProperties properties;
    LayerSource source; // Static or keyframed embedding state, not spatial pixels.
    ControlNetSettings control; // Adapter identity must match every referenced asset.
};

using Layer = std::variant<StaticBitmapLayer, StaticVectorLayer, DynamicBitmapLayer, DynamicVectorLayer, VideoLayer, SemanticSegmentLayer, PoseLayer, DepthLayer, LineArtLayer, CannyLayer, ScribbleLayer, MlsdLayer, NormalMapLayer, ShuffleLayer, TileLayer, ReferenceLayer, IpAdapterLayer>;

// Owned interleaved signed PCM16. A sample frame contains channelCount samples.
struct AudioAsset {
    std::string id;
    std::uint32_t sampleRate = 48000;
    std::uint16_t channelCount = 2;
    std::vector<std::int16_t> samples;

    friend bool operator==(const AudioAsset &, const AudioAsset &) = default;
};

struct AudioClip {
    std::string id;
    std::string name;
    std::string assetId;
    FrameIndex startFrame = 0;
    FrameIndex durationFrames = 1;
    std::uint64_t sourceOffsetSamples = 0; // Per-channel source sample frames.
    double gainDb = 0.0;
    bool enabled = true;

    friend bool operator==(const AudioClip &, const AudioClip &) = default;
};

struct AudioTrackLayer {
    std::string id;
    std::string name;
    bool muted = false;
    double gainDb = 0.0;
    std::vector<AudioClip> clips; // Ordered by startFrame; no intra-track overlap.

    friend bool operator==(const AudioTrackLayer &, const AudioTrackLayer &) = default;
};

// A caller-supplied spatial calibration; absence on a document means the
// default one pixel per pixel. Lengths are positive and the logical unit is
// owned UTF-8 text, independent of physical print DPI and pixel aspect ratio.
struct DocumentMeasurementScale {
    double pixelLength=1,logicalLength=1;
    std::string logicalUnit="pixel";
    friend bool operator==(const DocumentMeasurementScale&,const DocumentMeasurementScale&)=default;
};
// Validate finite positive lengths and bounded printable UTF-8 unit text.
IISHAREDCANVAS_EXPORT bool validMeasurementScale(const DocumentMeasurementScale &) noexcept;
// Convert a nonnegative pixel length/area into calibrated units. Failure means
// invalid input, invalid calibration or an unrepresentable result.
IISHAREDCANVAS_EXPORT std::optional<double> calibratedMeasurement(
    const std::optional<DocumentMeasurementScale> &,double pixelValue,bool area=false) noexcept;

struct Document {
    FormatVersion formatVersion;
    CanvasExtent extent;
    CanvasMode canvasMode = CanvasMode::Finite;
    InfiniteCanvas infiniteCanvas;
    Timeline timeline;
    std::vector<Asset> assets;
    std::vector<Layer> layers;
    std::vector<Frame> frames;
    std::optional<StableDiffusionMetadata> stableDiffusionMetadata;
    std::vector<AudioAsset> audioAssets;
    std::vector<AudioTrackLayer> audioTracks;
    DocumentAuthorship authorship;
    std::vector<Artboard> artboards; // Bottom-to-top group order; no nesting.
    std::optional<PublicationMetadata> publicationMetadata;
    SelectionLayerRelations relations; // Document-owned selections and layer relationships.
    DocumentPixelAspectRatio pixelAspectRatio; // Physical pixel width / height.
    // The sequence model is independent from the canvas frame timeline. Media
    // bytes are immutable, owned copies whose IDs are resolved by this document.
    std::optional<TimelineProject> sequenceProject;
    std::vector<TimelineOwnedMedia> sequenceMedia;
    // Authored pixel density in pixels per inch. An absent value means the
    // original physical resolution is unknown, not an assumed screen DPI.
    std::optional<double> pixelsPerInch;
    std::optional<DocumentMeasurementScale> measurementScale;
    // Non-painting work path; vector coordinates are relative to this world
    // origin, independently of layer selection and artboard transforms.
    std::optional<std::string> workPathAssetId;
    CanvasOrigin workPathOrigin;
    // Additional local-to-world affine; the origin is added after this map.
    AffineTransform workPathTransform;
    // Absence retains the legacy 8-bit RGB document contract.
    std::optional<DocumentColorEncoding> colorEncoding;
    // Ordered, non-printing document annotations; never layer or pixel data.
    std::vector<DocumentNote> notes;
    // Ordered, non-printing count groups and their document-space markers.
    std::vector<DocumentCountGroup> countGroups;
};

enum class AssetReferenceKind : std::uint8_t { Content, RasterMask, VectorMask, FilterMask, MaskStack, FillPattern, VideoFrame, DynamicVideoOriginal, WorkPath, DynamicVideoFootage, GroupVectorMask };
struct AssetReference {
    // WorkPath and GroupVectorMask are not layer-owned: their layerIndex equals
    // document.layers.size() and must not be dereferenced as a layer index.
    std::size_t layerIndex = 0;
    std::optional<std::size_t> frameIndex;
    std::optional<std::size_t> keyframeIndex;
    AssetReferenceKind kind = AssetReferenceKind::Content;
    std::optional<std::size_t> maskStackIndex;
};

// Updates the cached metadata dump and upgrades legacy documents on actual edits.
IISHAREDCANVAS_EXPORT void recordDocumentChange(Document &document);

IISHAREDCANVAS_EXPORT ContentKind contentKind(const Asset &asset) noexcept;
// ceil(frameCount * frameRate.denominator * sampleRate / frameRate.numerator).
// Invalid rates or uint64 overflow return nullopt.
IISHAREDCANVAS_EXPORT std::optional<std::uint64_t> audioSampleFrameCount(
    FrameIndex frameCount, FrameRate frameRate, std::uint32_t sampleRate) noexcept;
IISHAREDCANVAS_EXPORT AudioAsset *findAudioAsset(Document &document,
                                                const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const AudioAsset *findAudioAsset(const Document &document,
                                                      const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT AudioTrackLayer *findAudioTrack(Document &document,
                                                     const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const AudioTrackLayer *findAudioTrack(const Document &document,
                                                           const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT AudioClip *findAudioClip(AudioTrackLayer &track,
                                              const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const AudioClip *findAudioClip(const AudioTrackLayer &track,
                                                    const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT ContentKind contentKind(const Layer &layer) noexcept;
// Core artwork identity comes from its concrete layer/content alternative.
IISHAREDCANVAS_EXPORT LayerTiming layerTiming(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT LayerRepresentation layerRepresentation(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT std::optional<LayerKind> layerKind(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT bool isLineControlNetLayer(const Layer &) noexcept;
IISHAREDCANVAS_EXPORT LayerRole layerRole(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT std::optional<ControlNetKind> controlNetKind(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT const std::string &assetId(const Asset &asset) noexcept;
IISHAREDCANVAS_EXPORT LayerProperties &layerProperties(Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT const LayerProperties &layerProperties(const Layer &layer) noexcept;
// Detached compatibility/serialization view, never a writable source variant.
IISHAREDCANVAS_EXPORT LayerSource layerSource(const Layer &layer);
IISHAREDCANVAS_EXPORT StaticSource *staticLayerSource(Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT const StaticSource *staticLayerSource(const Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT KeyframedSource *keyframedLayerSource(Layer &layer) noexcept;
IISHAREDCANVAS_EXPORT const KeyframedSource *keyframedLayerSource(const Layer &layer) noexcept;
// Aggregate conversion; call validate afterwards, or use DocumentEditor setters.
IISHAREDCANVAS_EXPORT void setLayerSource(Layer &layer, LayerSource source);
IISHAREDCANVAS_EXPORT Layer makeBitmapLayer(LayerProperties properties, LayerSource source);
IISHAREDCANVAS_EXPORT Layer makeVectorLayer(LayerProperties properties, LayerSource source);
IISHAREDCANVAS_EXPORT bool layerExistsAt(const Document &document,
                                         const Layer &layer,
                                         FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT CanvasOrigin canvasOrigin(const Document &document) noexcept;
IISHAREDCANVAS_EXPORT CanvasRegion canvasRegion(const Document &document) noexcept;
// Allocated canvas plus all artboards, including hidden ones. Invalid bounds yield {}.
IISHAREDCANVAS_EXPORT CanvasRegion documentViewRegion(const Document &document) noexcept;
IISHAREDCANVAS_EXPORT Artboard *findArtboard(Document &, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const Artboard *findArtboard(const Document &, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT Asset *findAsset(Document &document,
                                       const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const Asset *findAsset(const Document &document,
                                             const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT RasterAsset *findRasterAsset(Document &document,
                                                   const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const RasterAsset *findRasterAsset(const Document &document,
                                                         const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT ChunkedRasterAsset *findChunkedRasterAsset(
    Document &document,
    const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const ChunkedRasterAsset *findChunkedRasterAsset(
    const Document &document,
    const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT RasterChunk *findRasterChunk(ChunkedRasterAsset &asset,
                                                   std::int32_t column,
                                                   std::int32_t row) noexcept;
IISHAREDCANVAS_EXPORT const RasterChunk *findRasterChunk(const ChunkedRasterAsset &asset,
                                                         std::int32_t column,
                                                         std::int32_t row) noexcept;
IISHAREDCANVAS_EXPORT VectorAsset *findVectorAsset(Document &document,
                                                   const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const VectorAsset *findVectorAsset(const Document &document,
                                                         const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT VideoAsset *findVideoAsset(Document &document, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const VideoAsset *findVideoAsset(const Document &document, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT std::optional<std::size_t> assetIndex(const Document &document,
                                                           const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT Layer *findLayer(Document &document,
                                      const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const Layer *findLayer(const Document &document,
                                             const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT StaticBitmapLayer *findStaticBitmapLayer(Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT const StaticBitmapLayer *findStaticBitmapLayer(const Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT StaticVectorLayer *findStaticVectorLayer(Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT const StaticVectorLayer *findStaticVectorLayer(const Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT DynamicBitmapLayer *findDynamicBitmapLayer(Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT const DynamicBitmapLayer *findDynamicBitmapLayer(const Document &, const std::string &) noexcept;
// Borrow the immutable original's asset identity for a frame in the layer's
// exposure. The pointer remains valid only while the layer is not modified.
IISHAREDCANVAS_EXPORT const std::string *dynamicVideoOriginalAt(const DynamicBitmapLayer &,FrameIndex) noexcept;
IISHAREDCANVAS_EXPORT DynamicVectorLayer *findDynamicVectorLayer(Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT const DynamicVectorLayer *findDynamicVectorLayer(const Document &, const std::string &) noexcept;
IISHAREDCANVAS_EXPORT VideoLayer *findVideoLayer(Document &document, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT const VideoLayer *findVideoLayer(const Document &document, const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT std::optional<std::size_t> layerIndex(const Document &document,
                                                           const std::string &id) noexcept;
IISHAREDCANVAS_EXPORT Frame *findFrame(Document &document,
                                      FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT const Frame *findFrame(const Document &document,
                                            FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT std::optional<std::size_t> frameIndex(
    const Document &document,
    FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT Keyframe *findKeyframe(Frame &frame,
                                            const std::string &layerId) noexcept;
IISHAREDCANVAS_EXPORT const Keyframe *findKeyframe(
    const Frame &frame,
    const std::string &layerId) noexcept;
IISHAREDCANVAS_EXPORT Keyframe *findKeyframe(Document &document,
                                            const std::string &layerId,
                                            FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT const Keyframe *findKeyframe(
    const Document &document,
    const std::string &layerId,
    FrameIndex frame) noexcept;
IISHAREDCANVAS_EXPORT std::optional<std::size_t> keyframeIndex(
    const Frame &frame,
    const std::string &layerId) noexcept;
IISHAREDCANVAS_EXPORT std::vector<AssetReference> assetReferences(
    const Document &document,
    const std::string &assetId);
IISHAREDCANVAS_EXPORT const Asset *resolveAssetAt(const Document &document,
                                                  const Layer &layer,
                                                  FrameIndex frame) noexcept;
// Returns one inclusive timeline cell at the first active frame of a static asset.
// Rendering continues to use LayerProperties::frameRange. Dynamic layers and
// unresolved assets have no static timeline cell.
IISHAREDCANVAS_EXPORT std::optional<LayerFrameRange> staticLayerTimelineRange(
    const Document &document, const Layer &layer) noexcept;
// Returns the default five-second range for a new dynamic layer at frame zero.
// Round up to a whole number of frames. Invalid rates and lengths outside the
// document frame count type have no range.
IISHAREDCANVAS_EXPORT std::optional<LayerFrameRange> defaultDynamicLayerTimelineRange(
    FrameRate frameRate) noexcept;

} // namespace iiSharedCanvas
