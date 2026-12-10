#pragma once

#include "Bitmap/BitmapEdit.h"
#include "Document/Document.h"
#include "iiSharedCanvas/Export.h"

#include <cstddef>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace iiSharedCanvas {

enum class FrameRenderStatus {
    Success,
    InvalidDocument,
    FrameOutOfRange,
    InvalidRegion,
    AssetResolutionFailed,
    LayerOutOfRange,
    ArtboardNotFound,
    InvalidOverlay,
};

struct FrameRenderResult {
    CanvasOrigin origin;
    RasterLayer pixels;
    FrameRenderStatus status = FrameRenderStatus::Success;
    std::string message;

    [[nodiscard]] bool ok() const noexcept
    {
        return status == FrameRenderStatus::Success;
    }
};

// Presentation policy, never persisted in the document or applied to source assets.
enum class RasterSampling { Nearest, Smooth };

// Compute a square-pixel extent using a positive rational pixel aspect and a
// caller-provided pixel budget. Failure means invalid or excessive geometry.
IISHAREDCANVAS_EXPORT std::optional<CanvasExtent> displayPixelExtent(CanvasExtent extent,
    DocumentPixelAspectRatio aspect,std::size_t maximumPixels=256ULL*1024*1024) noexcept;

// A borrowed, synchronous view of final asset pixels. Each tile is a
// BitmapPreviewTileSide square row-major tile aligned to that grid, in finite
// asset or chunk-grid space.
// Missing tiles sample the original asset. An optional layer identity scopes
// the preview when content is shared; video assets require that scope. An
// asset/scope pair may appear once, and tiles must not repeat. Views remain
// alive and unmodified until the synchronous render returns.
struct FrameBitmapOverlay {
    std::string_view assetId;
    std::span<const BitmapPreviewTile> tiles;
    std::string_view layerId;
};

struct FrameRenderTileRequest {
    CanvasRegion region;
    CanvasExtent outputExtent;
    RasterSampling sampling = RasterSampling::Nearest;
};

struct FrameRenderTile {
    CanvasRegion region;
    RasterLayer pixels;
};

struct FrameTileRenderResult {
    std::vector<FrameRenderTile> tiles;
    FrameRenderStatus status = FrameRenderStatus::Success;
    std::string message;

    [[nodiscard]] bool ok() const noexcept
    {
        return status == FrameRenderStatus::Success;
    }
};

// Detached mask coverage in the source raster's local pixel grid. The caller
// controls the output and actual feather-work budgets and owns the result.
// The selected raster mask is sampled even when it is temporarily disabled.
struct FrameMaskCoverageResult {
    CanvasExtent extent;
    std::vector<double> coverage;
    // Includes sample lookup, kernel construction and uncached tile work.
    // This allows a caller to enforce one budget across several frames.
    std::uint64_t workUnits = 0;
    FrameRenderStatus status = FrameRenderStatus::Success;
    std::string message;
    [[nodiscard]] bool ok() const noexcept { return status==FrameRenderStatus::Success; }
};
IISHAREDCANVAS_EXPORT FrameMaskCoverageResult renderRasterMaskCoverage(const Document &document,
    const std::string &layerId,FrameIndex frame,std::size_t maximumPixels,std::uint64_t maximumFeatherWork);
// Evaluate the same raster mask at each pixel center of a caller-specified
// document-coordinate region. This preserves unlinked masks and non-unit
// layer transforms during native-color composition. No input is retained;
// the detached output and feather computation obey the caller's budgets.
IISHAREDCANVAS_EXPORT FrameMaskCoverageResult renderRasterMaskCoverageRegion(const Document &document,
    const std::string &layerId,FrameIndex frame,CanvasRegion region,
    std::size_t maximumPixels,std::uint64_t maximumFeatherWork);

struct FrameLayerTileRenderResult {
    std::size_t layerIndex = 0;
    std::string layerId;
    bool visible = false; // Effective visibility at the requested frame.
    double opacity = 1.0;
    RasterBlendMode blendMode = RasterBlendMode::SourceOver;
    std::vector<FrameRenderTile> tiles;
    FrameRenderStatus status = FrameRenderStatus::Success;
    std::string message;
    LayerRole role = LayerRole::Artwork;
    bool spatial = true; // False for embedding data: no raster preview tiles exist.
    std::optional<std::string> artboardId;
    double fillOpacity = 1;
    bool clippedToBelow = false;
    bool blendClippedAsGroup = true;
    std::optional<BlendIf> blendIf;
    // Present only for a backdrop-dependent adjustment. Tiles contain its
    // transformed coverage; the operation is evaluated during composition.
    std::optional<ColorAdjustment> adjustment;

    [[nodiscard]] bool ok() const noexcept
    {
        return status == FrameRenderStatus::Success;
    }
};

struct FrameLayerBatchRenderResult {
    std::vector<FrameRenderTileRequest> requests;
    std::vector<FrameLayerTileRenderResult> layers;
    FrameRenderStatus status = FrameRenderStatus::Success;
    std::string message;
    std::vector<Artboard> artboards; // Detached composition metadata, in document order.
    LayerGroupTree groups; // Detached nested-group composition metadata.
    // When group effects require a halo, requests and layer tiles include the
    // padded samples. Composition returns these original requests instead.
    // Empty means the layer and output requests are identical.
    std::vector<FrameRenderTileRequest> outputRequests;
    // When true, artboard-owned layer tiles are unclipped and the compositor
    // clips the complete board once after its background, groups and styles.
    // Single-layer render results remain individually clipped.
    bool deferArtboardClipping = false;
    // Detached vector assets referenced by the copied group tree. A batch may
    // outlive its source document; composition must never borrow that document.
    std::vector<VectorAsset> groupVectorMaskAssets;

    [[nodiscard]] bool ok() const noexcept
    {
        return status == FrameRenderStatus::Success;
    }
};

IISHAREDCANVAS_EXPORT FrameRenderResult renderFrame(const Document &document,
                                                     FrameIndex frame);
IISHAREDCANVAS_EXPORT FrameRenderResult renderFrame(const Document &document,
    FrameIndex frame, std::span<const FrameBitmapOverlay> overlays);
// Render the complete view at square-pixel display proportions. Native
// renderFrame retains document pixel coordinates for editing and serialization.
// Width is rounded to the nearest integer, at least one; requests exceeding
// the supplied output-pixel budget fail before allocating the display buffer.
IISHAREDCANVAS_EXPORT FrameRenderResult renderDisplayFrame(const Document &document,
    FrameIndex frame,RasterSampling sampling=RasterSampling::Smooth,
    std::size_t maximumPixels=256ULL*1024*1024);
// Only this artboard's background and owned artwork; loose/other artwork is excluded.
IISHAREDCANVAS_EXPORT FrameRenderResult renderArtboard(
    const Document &document, FrameIndex frame, const std::string &artboardId);
IISHAREDCANVAS_EXPORT FrameRenderResult renderArtboard(
    const Document &document, FrameIndex frame, const std::string &artboardId,
    CanvasExtent outputExtent, RasterSampling sampling = RasterSampling::Nearest);
// World-space crop contained by this artboard; retains its isolated composition.
IISHAREDCANVAS_EXPORT FrameRenderResult renderArtboardRegion(
    const Document &document, FrameIndex frame, const std::string &artboardId,
    CanvasRegion region, CanvasExtent outputExtent,
    RasterSampling sampling = RasterSampling::Nearest);
IISHAREDCANVAS_EXPORT FrameRenderResult renderArtboardRegion(
    const Document &document, FrameIndex frame, const std::string &artboardId,
    CanvasRegion region, CanvasExtent outputExtent, RasterSampling sampling,
    std::span<const FrameBitmapOverlay> overlays);
// Finite requests stay inside documentViewRegion. Infinite requests can sample
// any bounded world region without editing the persisted origin or extent.
IISHAREDCANVAS_EXPORT FrameRenderResult renderFrameRegion(
    const Document &document,
    FrameIndex frame,
    CanvasRegion region,
    CanvasExtent outputExtent);
IISHAREDCANVAS_EXPORT FrameRenderResult renderFrameRegion(
    const Document &document,
    FrameIndex frame,
    CanvasRegion region,
    CanvasExtent outputExtent,
    RasterSampling sampling);
IISHAREDCANVAS_EXPORT FrameRenderResult renderFrameRegion(
    const Document &document, FrameIndex frame, CanvasRegion region,
    CanvasExtent outputExtent, RasterSampling sampling,
    std::span<const FrameBitmapOverlay> overlays);
IISHAREDCANVAS_EXPORT FrameTileRenderResult renderFrameTiles(
    const Document &document,
    FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests);
IISHAREDCANVAS_EXPORT FrameTileRenderResult renderFrameTiles(
    const Document &document, FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays);
IISHAREDCANVAS_EXPORT FrameLayerTileRenderResult renderFrameLayerTiles(
    const Document &document,
    FrameIndex frame,
    std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests);
IISHAREDCANVAS_EXPORT FrameLayerTileRenderResult renderFrameLayerTiles(
    const Document &document, FrameIndex frame, std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays);
IISHAREDCANVAS_EXPORT FrameLayerBatchRenderResult renderFrameLayers(
    const Document &document,
    FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests);
IISHAREDCANVAS_EXPORT FrameLayerBatchRenderResult renderFrameLayers(
    const Document &document, FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays);
IISHAREDCANVAS_EXPORT FrameTileRenderResult composeFrameLayers(
    const FrameLayerBatchRenderResult &layers);

} // namespace iiSharedCanvas
