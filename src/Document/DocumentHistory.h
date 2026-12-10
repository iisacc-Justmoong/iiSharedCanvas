#pragma once

#include "Bitmap/BitmapEdit.h"
#include "Document/DocumentEditor.h"
#include "Document/LayerLayout.h"
#include "Document/CanvasGeometry.h"
#include "Document/LayerTransactions.h"
#include "Document/AppearanceBake.h"
#include "Document/VideoSourceFramePlan.h"
#include "iiSharedCanvas/Export.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <string>
#include <variant>
#include <vector>

struct StrokePoint;

namespace iiSharedCanvas {
class DocumentFile;
struct BitmapBrush;

enum class DocumentHistoryOverflow { Reject, EvictOldest };
enum class StrokeCanvasMode { Clip, Grow };
enum class PixelPreviewCanvasMode { Clip, Grow };
struct DocumentHistoryLimits {
    std::size_t maximumBytes = 64 * 1024 * 1024;
    std::size_t maximumEntries = 32;
    std::size_t maximumBitmapPatches = 65536;
    std::size_t maximumBitmapInputBytes = 1024ULL * 1024 * 1024;
    DocumentHistoryOverflow overflow = DocumentHistoryOverflow::Reject;
};
enum class DocumentHistoryCode {
    None, NotBound, InvalidArgument, BudgetExceeded, LimitExceeded, Conflict,
    EditRejected, PersistenceFailure, NoUndo, NoRedo, Reentrant, PreviewActive, NoPreview
};
// Value returned to the caller after a history operation. Its diagnostic
// accessor is part of the native shared-library ABI on every platform.
struct IISHAREDCANVAS_EXPORT DocumentHistoryResult {
    DocumentHistoryCode code = DocumentHistoryCode::None;
    bool changed = false;
    std::size_t entryBytes = 0;
    std::size_t evictedEntries = 0;
    std::size_t discardedRedoEntries = 0;
    [[nodiscard]] bool ok() const noexcept { return code == DocumentHistoryCode::None; }
    [[nodiscard]] std::string_view message() const noexcept;
};
struct DocumentHistoryStatistics {
    std::size_t undoEntries = 0, redoEntries = 0;
    // Logical retained command storage; not allocator overhead or process RSS.
    std::size_t retainedBytes = 0;
};

// A document-domain layer change. It contains no history cursor, UI selection,
// file owner or application policy, so one definition can be used by any
// coordinator that needs to order changes with other commands.
enum class LayerChangeField { Name, Visible, Opacity, Transform, Blend, Order, Appearance };
// Appearance snapshots are immutable and separately owned so scalar history
// entries do not inherit the size of the complete appearance value.
using LayerAppearanceValue = std::shared_ptr<const LayerAppearance>;
using LayerChangeValue = std::variant<std::string, bool, double, AffineTransform,
                                      RasterBlendMode, std::size_t, LayerAppearanceValue>;
struct IISHAREDCANVAS_EXPORT LayerChange final {
    std::string id;
    LayerChangeField field;
    LayerChangeValue before, after;

    [[nodiscard]] static LayerChangeValue read(const Document &, const Layer &, LayerChangeField);
    [[nodiscard]] static bool same(LayerChangeField, const LayerChangeValue &, const LayerChangeValue &) noexcept;
    [[nodiscard]] DocumentEditResult apply(DocumentEditor &, bool forward) const;
    [[nodiscard]] DocumentEditResult applyValue(DocumentEditor &, const LayerChangeValue &) const;
    // Order is structural and cannot be swapped through LayerProperties.
    [[nodiscard]] static bool swapProperty(LayerProperties &, LayerChangeField, LayerChangeValue &) noexcept;
    [[nodiscard]] std::size_t retainedBytes() const noexcept;
};

// Restores one property and document metadata unless explicitly committed.
// The document and layer must outlive the guard. Structural order and the
// immutable appearance snapshot use their own edit transactions.
class IISHAREDCANVAS_EXPORT LayerPropertyGuard final {
public:
    LayerPropertyGuard(Document &, Layer &, LayerChangeField);
    ~LayerPropertyGuard() noexcept;
    LayerPropertyGuard(const LayerPropertyGuard &)=delete;
    LayerPropertyGuard &operator=(const LayerPropertyGuard &)=delete;
    void commit() noexcept { active_=false; }
    [[nodiscard]] const DocumentAuthorship &beforeAuthorship() const noexcept { return authorship_; }
    [[nodiscard]] FormatVersion beforeVersion() const noexcept { return version_; }
private:
    Document &document_;
    LayerProperties &properties_;
    LayerChangeField field_;
    LayerChangeValue value_;
    DocumentAuthorship authorship_;
    FormatVersion version_;
    bool active_=true;
};

// Single-threaded coordinator. The document or file must outlive this object.
// Callers must route tracked edits through this instance; reset explicitly
// discards history and rebases after another editor changes the owner.
class IISHAREDCANVAS_EXPORT DocumentHistory final {
public:
    explicit DocumentHistory(Document &document, DocumentHistoryLimits limits = {});
    explicit DocumentHistory(DocumentFile &file, DocumentHistoryLimits limits = {});
    ~DocumentHistory();
    DocumentHistory(const DocumentHistory &) = delete;
    DocumentHistory &operator=(const DocumentHistory &) = delete;
    DocumentHistory(DocumentHistory &&) = delete;
    DocumentHistory &operator=(DocumentHistory &&) = delete;

    [[nodiscard]] bool isBound() const noexcept;
    [[nodiscard]] bool canUndo() const noexcept;
    [[nodiscard]] bool canRedo() const noexcept;
    // Views stay valid until the next mutating history call or destruction.
    [[nodiscard]] std::string_view undoLabel() const noexcept;
    [[nodiscard]] std::string_view redoLabel() const noexcept;
    // Stable for the lifetime of an entry, including movement between stacks.
    // IDs are never reused by this history, even after reset or branch changes.
    [[nodiscard]] std::optional<std::uint64_t> undoEntryId() const noexcept;
    [[nodiscard]] std::optional<std::uint64_t> redoEntryId() const noexcept;
    // Borrowed read-only owner; null after a file binding is closed or replaced.
    [[nodiscard]] const Document *document() const noexcept;
    [[nodiscard]] DocumentHistoryStatistics statistics() const noexcept;
    [[nodiscard]] const DocumentHistoryLimits &limits() const noexcept;

    // All patches address one finite or chunked bitmap asset. They are borrowed
    // only for this call and become one compact, reversible history entry.
    DocumentHistoryResult replaceBitmapPatches(std::string_view assetId,
        std::span<const BitmapPatch> patches, std::string_view label = "Bitmap edit");
    // Publish detached pixels only for the selected layer and frame. A fresh
    // asset ID isolates shared data; unchanged surrounding frames retain their
    // original exposure. A static multi-frame layer becomes dynamic if needed.
    // The caller supplies its immutable original pixels; they are compared
    // exactly as well as the source revision to reject an out-of-band edit.
    // Dimensions, pixel/transparency/structure locks, history budgets and
    // durable writes are checked atomically before publication.
    DocumentHistoryResult replaceLayerFrameRaster(std::string_view layerId, FrameIndex frame,
        const RasterLayer &expectedSource, RasterAsset content, std::uint64_t expectedRevision,
        std::string_view label = "Apply image");
    // Atomically replace an existing raster's preview and optional immutable
    // 3D archive. The ID must already exist; expectedRevision is the observed
    // authorship revision. Both snapshots count against history and bitmap
    // input budgets. Locks, stale revisions, invalid values or persistence
    // failures leave the document and both history branches unchanged.
    // The caller owns synchronization and guarantees that the archive and
    // pixels describe the same scene; the SDK treats archive bytes as opaque.
    DocumentHistoryResult replaceScene3DRaster(RasterAsset content, std::uint64_t expectedRevision,
        std::string_view label = "Edit 3D layer");
    // Commit a detached set of native-color rasters and its document encoding
    // as one undoable change. Both versions, profile bytes and channel buffers
    // count toward the history budget. The source revision, exact asset values,
    // shared-layer locks and persistence are checked before publication.
    DocumentHistoryResult replaceColorRasters(std::optional<DocumentColorEncoding> encoding,
        std::vector<RasterAsset> rasters, std::uint64_t expectedRevision,
        std::string_view label = "Change color mode");
    // Atomically publish a complete sequence project and its owned source media.
    // Incoming new bytes are copied before publication; existing immutable
    // payloads may be reused. The owner and this history must outlive the call.
    // Unchanged document-owned media is shared and is not recharged per edit;
    // added or removed payloads count against the history byte budget. A failed
    // validation, conflict, persistence error or budget limit leaves the owner
    // unchanged; one undo restores the prior bundle.
    DocumentHistoryResult setSequenceProject(std::optional<TimelineProject> project,
        std::vector<TimelineOwnedMedia> media, std::string_view label = "Edit sequence");
    // The live result is written to the owner on every successful replacement.
    // Resolve the session explicitly before destroying this history object.
    // For live replacement and cancellation, changed reports a document
    // revision; for commit it reports publication of a non-empty entry.
    DocumentHistoryResult beginPixelPreview(std::string_view assetId,
        std::string_view label = "Pixel edit");
    // Unlike a live preview, staged replacements leave the owner untouched.
    // Grow is valid only for chunked infinite canvases. Each tile view remains
    // valid until the next mutating history call or destruction; the caller
    // renders final pixels as replacements with the layer transform. Grow uses
    // the untransformed chunk coordinates as canvas coordinates; it does not
    // account for transforms of layers that refer to the asset.
    // Staged replacement/cancellation report changed when the view must redraw.
    DocumentHistoryResult beginStagedPixelPreview(std::string_view assetId,
        PixelPreviewCanvasMode canvasMode = PixelPreviewCanvasMode::Clip,
        std::string_view label = "Pixel edit");
    [[nodiscard]] std::vector<BitmapPreviewTile> stagedPixelPreviewTiles() const;
    [[nodiscard]] std::optional<CanvasRegion> stagedPixelPreviewRegion() const noexcept;
    DocumentHistoryResult replacePixelPreview(std::span<const BitmapPatch> patches);
    DocumentHistoryResult commitPixelPreview();
    DocumentHistoryResult cancelPixelPreview();
    // Recovery for an unresolvable conflict: keep the current document pixels,
    // discard both history stacks, and release the session without a write.
    DocumentHistoryResult abandonPixelPreview();
    [[nodiscard]] bool pixelPreviewActive() const noexcept;
    [[nodiscard]] std::optional<std::uint32_t> pixelPreviewSourceAt(int x, int y) const noexcept;
    [[nodiscard]] std::size_t previewStorageBytes() const noexcept;
    [[nodiscard]] std::size_t previewPendingHistoryBytes() const noexcept;
    // Dirty bounds accumulate until cleared and remain readable after cancel.
    [[nodiscard]] DevicePixelRect previewDirtyBounds() const noexcept;
    void clearPreviewDirtyBounds() noexcept;
    // A streaming brush stroke owns the same global cursor as pixel previews.
    // Samples are processed synchronously; the input sequence is not retained.
    // End publishes one entry. Cancel restores the original pixels and keeps
    // the pre-existing redo branch. Resolve explicitly before destruction.
    DocumentHistoryResult beginStroke(std::string_view assetId, const BitmapBrush &brush,
        const StrokePoint &sample, std::string_view label = "Brush stroke");
    // Grow is valid only for chunked infinite canvases. Changed pixels outside
    // the original region grow the region, in the same reversible command.
    DocumentHistoryResult beginStroke(std::string_view assetId, const BitmapBrush &brush,
        const StrokePoint &sample, StrokeCanvasMode canvasMode,
        std::string_view label = "Brush stroke");
    DocumentHistoryResult continueStroke(const StrokePoint &sample);
    DocumentHistoryResult endStroke(const StrokePoint &sample);
    DocumentHistoryResult advanceStrokeTime(double seconds);
    DocumentHistoryResult rebaseStrokeTime(double seconds);
    DocumentHistoryResult cancelStroke();
    // Explicit conflict recovery: preserve the current pixels but discard all
    // history and the unresolvable stroke.
    DocumentHistoryResult abandonStroke();
    [[nodiscard]] bool strokeActive() const noexcept;
    [[nodiscard]] std::size_t strokeStorageBytes() const noexcept;
    [[nodiscard]] std::size_t strokePendingHistoryBytes() const noexcept;
    [[nodiscard]] DevicePixelRect strokeDirtyBounds() const noexcept;
    void clearStrokeDirtyBounds() noexcept;
    DocumentHistoryResult setLayerName(std::string_view id, std::string_view name);
    DocumentHistoryResult setLayerVisible(std::string_view id, bool visible);
    DocumentHistoryResult setLayerOpacity(std::string_view id, double opacity);
    DocumentHistoryResult setLayerTransform(std::string_view id, AffineTransform transform);
    DocumentHistoryResult setLayerBlendMode(std::string_view id, RasterBlendMode mode);
    // Atomically publish an appearance prepared by a mask or style operation.
    // The existing layer lock, document validation and history budget apply.
    DocumentHistoryResult setLayerAppearance(std::string_view id, LayerAppearance appearance);
    DocumentHistoryResult moveLayer(std::string_view id, std::size_t destinationIndex);
    // Apply the complete bottom-to-top order as one reversible transaction.
    // IDs must be a permutation of the current layers; structural locks and
    // document group/clipping validation are checked before publication.
    DocumentHistoryResult applyLayerOrder(std::span<const std::string> order,
        std::string_view label = "Arrange layers");
    // Publish a planner's order and optional empty-group anchors atomically.
    // Only stacking and anchor fields may change; locks, validation, history
    // budget and stale-state checks apply to the complete owner-thread edit.
    DocumentHistoryResult applyLayerArrangement(LayerArrangementResult plan,
        std::string_view label = "Arrange layers");
    // Apply caller-computed world-space displacements as a single history entry.
    // A locked, missing, duplicate or non-finite member rejects the entire edit.
    DocumentHistoryResult translateLayers(std::span<const LayerOffset> offsets,
        std::string_view label = "Align layers");
    // Commit an externally prepared merge or flatten as one budgeted entry.
    // Removed assets are captured losslessly; stale plans, locks, validation,
    // allocation and durable-write failures leave both document and cursor intact.
    DocumentHistoryResult applyLayerTransaction(LayerTransactionPlan plan,
        std::string_view label = "Layer transaction");
    // Render and publish all eligible masks or styles as one reversible edit.
    // Prefix and every work limit are explicit caller-owned inputs; locked
    // layers are retained. A failed plan, conflict or budget check publishes
    // nothing. This object and its bound document remain owner-thread only.
    DocumentHistoryResult bakeLayerAppearance(AppearanceBakeKind,const AppearanceBakeLimits&,
        std::string assetPrefix,std::string_view label = "Flatten layer appearance");
    // Publish an already prepared owner-thread result with the same conflict,
    // lock, history and persistence guarantees as bakeLayerAppearance.
    DocumentHistoryResult applyAppearanceBake(AppearanceBakeResult,std::string assetPrefix,
        std::string_view label = "Flatten layer appearance");
    // Publish a non-destructive canvas resize or crop as one reversible edit.
    // Source revision, transform locks, coordinate bounds and history budgets
    // are checked before any memory or file state is committed.
    DocumentHistoryResult applyCanvasGeometry(const CanvasGeometryPlan &plan,
        std::string_view label = "Resize canvas");
    // Commit a detached whole-document transform as one reversible edit.
    // Publication rejects stale plans, locked layers and unsupported raster replacement.
    DocumentHistoryResult applyCanvasAffine(const CanvasAffinePlan &plan,
        std::string_view label = "Transform canvas");
    // Preserve the exact positive rational as one reversible document edit.
    DocumentHistoryResult setPixelAspectRatio(DocumentPixelAspectRatio ratio,
        std::string_view label = "Pixel aspect ratio");
    // Set or clear authored pixels per inch as one durable undoable metadata
    // edit. Unknown resolution is represented by nullopt, never inferred.
    DocumentHistoryResult setPixelsPerInch(std::optional<double> resolution,
        std::string_view label = "Physical resolution");
    // Set an independent document measurement calibration; null restores the
    // default pixel scale. Validation, history limits and conflicts are atomic.
    DocumentHistoryResult setMeasurementScale(std::optional<DocumentMeasurementScale>,
        std::string_view label = "Measurement scale");
    // Publish a detached ordered note set as one reversible document edit.
    // The bound owner must outlive this coordinator and serialize all edits;
    // stale state, invalid values or exceeded history limits publish nothing.
    DocumentHistoryResult setDocumentNotes(std::vector<DocumentNote>,
        std::string_view label = "Document notes");
    // Replace the complete owned count collection as one atomic, budgeted and
    // reversible edit. The document owner serializes access and outlives history.
    DocumentHistoryResult setDocumentCountGroups(std::vector<DocumentCountGroup>,
        std::string_view label = "Document counts");
    // Refer to an existing document-owned vector asset, or clear the work path.
    // The history entry changes only the reference; it never deletes assets.
    DocumentHistoryResult setWorkPath(std::optional<std::string>,CanvasOrigin origin = {},
        std::string_view label = "Work path");
    // Replace one path in a vector asset as an undoable, lock-aware operation.
    // Compound-shape expressions retain their node indices and other operands.
    DocumentHistoryResult replaceVectorPath(std::string_view assetId,std::size_t index,VectorPath path,
        std::string_view label = "Edit vector path");
    // Frame rate and frame count change together as one validated command.
    // Existing frames, motion keys and audio clips are never silently trimmed.
    DocumentHistoryResult setTimeline(Timeline timeline, std::string_view label = "Document timing");
    // Publish a detached frame plan as one undo entry. The plan is borrowed
    // for this call; stale source/timing, locks, invalid data, allocation,
    // persistence and history-budget failures leave document and history intact.
    DocumentHistoryResult applyVideoSourceFrames(const VideoSourceFrameEditPlan &plan,
        std::string_view label = "Edit video frames");
    // Replace the placements of a dynamic video with preserved originals as
    // one reversible operation. Assets remain document-owned, and callers
    // serialize access; stale history, invalid placements or locks reject it.
    DocumentHistoryResult setDynamicVideoFrames(std::string_view layerId,std::vector<KeyframePlacement>,
        std::string_view label = "Edit dynamic video frames");
    // Replace an explicitly prepared playback value in one undoable edit.
    // Referenced raster frames must already belong to the document and remain
    // available while the caller retains this history entry.
    DocumentHistoryResult setVideoPlayback(std::string_view layerId,VideoPlayback playback,
        std::string_view label = "Edit video playback");
    // Publishes all selection and layer relationships as one budgeted command.
    DocumentHistoryResult setSelectionLayerRelations(SelectionLayerRelations relations,
        std::string_view label = "Selection and layer relationships");
    // A layer references already existing assets. Removing it retains those
    // assets and records its frame-owned keys for an atomic undo.
    DocumentHistoryResult insertLayer(Layer layer, std::size_t index = AppendDocumentIndex,
        std::string_view label = "Add layer");
    DocumentHistoryResult insertKeyframedLayer(Layer layer, std::vector<KeyframePlacement> keyframes,
        std::size_t index = AppendDocumentIndex, std::string_view label = "Add layer");
    DocumentHistoryResult removeLayer(std::string_view id, std::string_view label = "Remove layer");
    // Atomically creates one static layer and its raster, chunked raster,
    // vector or owned linked-canvas asset. Undo/redo restore lossless content.
    DocumentHistoryResult insertLayerWithAsset(Asset asset, Layer layer,
        std::size_t layerIndex = AppendDocumentIndex,
        std::size_t assetIndex = AppendDocumentIndex,
        std::string_view label = "Create layer");
    // Remove a static raster, chunked raster, vector or linked layer and its asset as
    // one command. An asset referenced by any other layer is retained and the
    // command returns Conflict; removeLayer can remove only the layer instead.
    DocumentHistoryResult removeLayerWithAsset(std::string_view id,
        std::string_view label = "Delete layer and asset");
    // Replace the shared owned copy as one reversible, budgeted command.
    DocumentHistoryResult replaceLinkedCanvasAsset(LinkedCanvasAsset asset,
        std::string_view label = "Replace linked canvas");
    // Replaces a document-owned fill or adjustment as a single budgeted edit.
    DocumentHistoryResult replaceProceduralContent(Asset content,
        std::string_view label = "Edit layer content");
    DocumentHistoryResult undo();
    DocumentHistoryResult redo();
    // Discards both stacks and adopts the owner's current revision without
    // changing the document. A closed/reopened file requires a new instance.
    DocumentHistoryResult reset();

private:
    class Impl;
    std::unique_ptr<Impl> m_impl;
};
} // namespace iiSharedCanvas
