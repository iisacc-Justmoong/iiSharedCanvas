# iiSharedCanvas

[Windows build and execution](docs/WindowsBuildAndRun.md)

The Qt-free `iiSharedCanvas::Native` package also exports PCM16 WAV I/O,
the decoded Camera RAW model and validation, and bounded document previews.
Its `AsyncFrameRenderQueue` accepts an application-owned executor, coalesces
requests, and delivers independently rendered layers and composite tiles without
Qt; wakeups run on executor threads and the application owns UI dispatch.
The optional `iiSharedCanvas::Gui` package provides an iiGUI/LVUI view source,
pointer and navigation routing, immutable frame presentation, and a tile cache
that retains unchanged images across document revisions. Applications supply
their own document, editor, callbacks, scheduling and accessibility semantics;
rotated or reflected views use full-frame presentation. See the [canvas
presentation contract](docs/NATIVE_CANVAS_PRESENTATION.md). The complete Qt
Quick editor workflow has not yet been replaced.
The native package exports its editable path model as SVG or gzip SVGZ, and
exports timeline pages to PDF with vector paths and transparent raster content.
Non-normal blends and layer appearances require explicit page rasterization.
An application-owned iiXml and iiCompression example imports the editable
SVG/SVGZ subset emitted by the native exporter; general editable SVG import
remains a legacy capability.
See [the canonical SVG adapter](docs/XML_SVG_IMPORT.md) for its strict limits.
An additional application-owned iiGUI example rasterizes a restricted SVG/SVGZ
subset, including linear gradients, and reports the loss of vector editability.
It does not yet replace general SVG or PDF rasterization.
WAV publication does not overwrite an existing file; previews read snapshots
or committed working-file content without editing the source. The RAW model is
not a proprietary camera-file decoder. See [Native](docs/NATIVE.md).
The native package also exposes `upgradeIiscFile` and installs `iisc-upgrade`;
they preserve the snapshot or working-file storage kind and reject existing
output files. Current in-place upgrades are no-ops.
Native `iisc-import` and `iisc-export-psd` use the supported layered PSD and
OpenRaster subset without Qt. They preserve the input and reject existing
outputs unless PSD overwrite is explicitly requested.
The native timeline interchange API publishes FCP XML, FCPXML, PNG and WAV
media, a manifest, and a source snapshot as a new directory using iiFileProvider
Native 0.11.1 or later. The native `iisc-export-timeline` command accepts a
snapshot or working file and provides the same non-overwriting export.
For video, the native `VideoFrameDecoder` interface lets applications inject a
codec and convert bounded, display-oriented frames into a video asset or
dynamic bitmap document. A codec implementation and file I/O remain the
application's responsibility. The `example/VisualCodecVideoDecoder` adapter
composes iiVisualCodec 0.4.2 for a limited set of video, including canonical
right-angle display matrices and optional timing and pixel-aspect normalization;
see [the decoder
contract](docs/VIDEO_FRAME_DECODER.md) for its limits.
The matching `VideoFrameEncoder` lets applications encode a selected rendered
frame range; the iiVisualCodec example supports lossless FFV1 and explicit
alpha matting for opaque codecs. Audio is omitted with a warning. See [the
encoder contract](docs/VIDEO_FRAME_ENCODER.md) for its limits.
The [Qt migration status](docs/QT_MIGRATION.md) records the remaining feature
and SDK-independence work; the legacy Qt API remains the default for now.

Current source package: **0.42.0**. Native `DocumentHistory` provides a
staged final-pixel preview: borrowed tiles and optional infinite-canvas growth
remain separate from the owner until one synchronous commit. Cancel leaves the
document revision unchanged. Synchronous frame, layer, tile, region and
artboard-region render calls can apply borrowed replacement tiles before
transforms, filters and masks. Application input and cache invalidation remain
the consumer's responsibility. See [frame overlays](docs/FRAME_OVERLAY.md).
Growth
uses untransformed chunk coordinates and does not infer a referring layer's
transform. See
[document history](docs/DOCUMENT_HISTORY.md) for ownership and failure rules.
Native `DocumentHistory` can also opt a
chunked infinite-canvas stroke into automatic growth. Changed pixels, allocated
chunks and the expanded canvas region share one undo entry; cancellation and
undo restore the prior region. Current working files commit the header and
touched tiles together. Existing strokes remain clipped by default. See
[document history](docs/DOCUMENT_HISTORY.md) for bounds, failure and recovery.
Native `DocumentHistory` can remove
a static raster, chunked-raster or vector layer together with its unshared asset,
and can change the rational frame rate and frame count as one validated command.
Existing references, frames, motion and audio are never silently discarded.
The current working-file timing path commits the header and authorship without
copying image or audio payloads. The bounded asset snapshot can reject a large
high-entropy deletion; there is no disk spill. See
[document history](docs/DOCUMENT_HISTORY.md) for the complete contract.
Native `DocumentHistory` also owns
a streaming finite or chunked bitmap stroke alongside its other ordered
commands. Samples and stationary brush-clock ticks update the live result;
finishing publishes one bounded undo entry and cancellation restores its source
while preserving redo. Working-file increments and cancellation are durable
transactions, so callers must resolve interruptions and handle errors explicitly.
See [document history](docs/DOCUMENT_HISTORY.md) for the session contract and
remaining application integration. Native `DocumentHistory` can also create
a static layer and its new raster, chunked raster or vector asset as one
reversible command. Its lossless, budgeted asset snapshot stores runs for
uniform raster areas and rejects over-budget content before publication. It
does not spill history to disk; highly detailed imports can exceed the budget.
See [document history](docs/DOCUMENT_HISTORY.md) for conflict, memory and file
transaction boundaries. Native `DocumentHistory` also records
layer insertion, keyframed insertion and deletion alongside bitmap and layer
property edits in the same undo/redo sequence. It retains layer metadata and
frame-owned asset references; referenced assets remain in the document. See
[document history](docs/DOCUMENT_HISTORY.md) for conflict, budget, transactional
and application-adoption limits. Native working-file layer insertion,
keyframed insertion, deletion and reordering commit structural records without
copying raster or audio assets. Layer deletion retains the referenced assets and
removes the layer's frame keys. Legacy working files use the existing migration
path; see [layer file edits](docs/LAYER_FILE_EDITS.md) for transactional limits.
Raster and vector masks are sampled
at native resolution through bounded, shared region tiles, including their
Gaussian feather halos. Large referenced masks no longer require a full mask
copy and coverage plane for a small render request. See
[mask region rendering](docs/MASK_REGIONS.md) for limits, compatibility and costs.
Native `DocumentHistory` coordinates
bitmap patches and supported layer changes in one ordered, budgeted undo/redo
history for memory documents and working files. Pixel preview sessions expose
their original source, replace the entire visible result, and publish one history
entry only on commit. Live working-file previews are durable per replacement;
staged previews are not written until commit. Callers must explicitly resolve
the session and handle interrupted recovery. It does not automatically track
edits made outside the coordinator or group commands across assets. See
[document history](docs/DOCUMENT_HISTORY.md) for ownership, conflict detection,
logical budget accounting, failure behavior, and remaining application work.
Bitmap editors use bounded region history
and atomic multi-patch edits through iiPaintEngine 0.5.4. Undo preserves finite
asset dimensions and sparse chunk presence; brush previews retain touched pixel
tiles instead of complete asset snapshots. The default history policy rejects
over-budget commands before publication. Explicit eviction reports its count.
Rebuild consumers that used older editor layouts; this history feature used IISC 1.22. See
[bitmap region history](docs/BITMAP_HISTORY.md) for budgets, conflict handling,
file-transaction boundaries and remaining full-document operations. Native file-bound
same-size bitmap edits commit touched tiles directly, without cloning the document;
see [file-bound bitmap regions](docs/BITMAP_FILE_REGIONS.md) for limits and fallbacks.
Native working-file snapshots transfer their validated decoded pixels to the detached
result without an additional full-document copy; the temporary file, complete decode
and prior caller output still consume resources. The SQLite backup default is five
minutes and Native callers can supply a positive timeout in milliseconds; it does not
bound opening, decoding or validation. `iisc-working verify` and `upgrade-storage
--dry-run` expose the same option. See [working-file tiles](docs/WORKING_FILE_TILES.md).
File-bound layer name, visibility, opacity, transform and blend edits update the
layer record and authorship without copying raster assets. See
[layer file edits](docs/LAYER_FILE_EDITS.md) for transactional boundaries and fallbacks.

In 0.33.2, bitmap editors added an explicit
monotonic stroke clock for stationary airbrush and pulled-string catch-up.
Rebasing excludes suspended time without emitting paint or revising the document.
See [stroke clocks](docs/BITMAP_CLOCK.md).

In 0.33.1, mixer and smudge began reading the bound asset's
stroke-start pixels through iiPaintEngine 0.5.3. Negative origins and chunk
boundaries share the same source coordinates; unloaded smudge preserves empty
content and transferred alpha. See [wet brush sampling](docs/BITMAP_WET_BRUSH.md).

In 0.33.0, bitmap editors added measured
`StrokePoint` samples with tilt, stylus rotation, custom dynamics and monotonic
seconds. Sparse runtime pixel tiles retain stroke opacity across input events.
Editor layouts changed: rebuild consumers for ABI 0.33. The canonical format
remains 1.22 and stores pixels, never input paths. See [bitmap input](docs/BITMAP_INPUT.md).

In 0.32.0, native format 1.22 added common
publication metadata in the same `.iisc` file: title, description, ordered
canvas captions and alternative text, cover and typed publication settings.
Both snapshots and working files preserve it without a companion document.
See [Publication metadata](docs/PUBLICATION_METADATA.md). Consumers passing
`Document` by value must rebuild for ABI 0.32.

In 0.31.4, `renderArtboardRegion` renders a bounded
world-space crop of one isolated artboard using the native composition pipeline.
One-pixel requests retain masks, transforms, dynamic sources, background and
world-coordinate blend behavior without allocating the full artboard output.

In 0.31.3, `DocumentFile::readSnapshot` added a complete,
detached native document without modifying its source or imposing preview bounds.
Legacy snapshots, read-only working files and committed WAL contents share the
existing bounded input reader. Failures preserve the caller's prior output.

Frame navigation reuses the immutable render snapshot without incrementing the
document revision or notifying an edit.
Dynamic bitmap/vector sampling and coalesced seeks are covered by native adapter
regressions. Detached native transform previews use `refreshPreview()` to redraw
without publishing a document edit; writable file bindings reject that path.
Earlier versioned feature notes remain historical.


The private media error constructor is inline so independently compiled timeline
writer tests do not depend on an unexported DLL symbol on Windows. Its UTF-8
message contract is covered by the timeline XML writer regression test.
PSD CLI security tests create real Windows symbolic links, not `.lnk` shortcuts;
Windows Developer Mode or the symbolic-link privilege is required for these fixtures.

iiSharedCanvas is a C++23 document and authoring foundation for composing
raster artwork, native vector paths, self-contained video, and interpolated
motion graphics on one canvas. It also provides format-neutral decoded Camera RAW authoring
data for import pipelines and a format-neutral video-editing timeline model.
It is the authoritative canvas standard for iisacc
products; applications adopt its model and format through application-owned
adapters.

The repository contains the versioned in-memory model, validation rules,
deterministic keyframe evaluation, bounded mixed image/vector/video tile rendering,
an editable raster-asset boundary, sparse infinite-canvas chunks, asynchronous
Qt Quick scene-graph presentation, CMake package export, canonical `.iisc`
serialization, write-through document files, and contract tests. Cross-platform
device profiling, partial decode, and hardware power-loss testing remain later
milestones.

Consumer applications do not shape this public contract in parallel. A library
change is completed and verified here first; consumers then conform to that
fixed version through their own bridges. Existing product ViewModels, QML names,
session-layer models, and tool conventions are not compatibility requirements
for iiSharedCanvas.

## Write-through authoring

For read-only thumbnails, `renderDocumentPreview` and `readIiscPreview` return
bounded, aspect-preserving composed pixels, including legacy snapshots and live
SQLite/WAL working files. Existing files need no resave. See
[Document previews](docs/DOCUMENT_PREVIEWS.md) for the public API, limits and tests.

`DocumentFile` owns a working canvas file. Bind the structural, vector, bitmap,
chunked-bitmap, or Qt editors to that file: every accepted content change is
written before its editing call returns, including stroke increments, cancel,
undo, and redo. Changed records and pixel spans are updated transactionally;
there is no manual save, delayed autosave, or whole-document dump per edit.

`CanvasItem::createFile` and `openFile` expose the working-file path to Qt Quick.
`DocumentFile::edit` covers application-defined aggregate edits with the same
validation and failure rollback. The committed document is const; standalone
`Document` and pathless canvas creation remain explicitly in-memory APIs.
Working files use SQLite, while `encodeIisc` and `decodeIisc` retain the legacy
binary snapshot contract for explicit interchange. Existing snapshot files
are never silently converted or overwritten. See [the persistence contract](docs/PERSISTENCE.md).

Working-file transactions and preview snapshots share the source-identity access
scope provided by iiFileProvider Native 0.8.3 and its 0.7.3 GUI adapter. Only actual
I/O is coordinated: edit callbacks, rendering and idle connections stay outside
the scope. Successful writes enqueue fresh file presentation after releasing it.
This supplements SQLite locking and keeps the existing durability/conflict rules.

The installed `iisc-upgrade drawing.iisc` tool explicitly upgrades either a binary
snapshot or a SQLite working file to the current IISC model in place.
`iisc-upgrade old.iisc new.iisc` keeps the source and creates a new file of the same
storage kind. It preserves artwork, animation, metadata and authorship, leaves
current inputs unchanged, rejects future/corrupt inputs, and never overwrites an
explicit output path. Working-file upgrades use `DocumentFile::upgradeFormat()`
with the existing transaction and conflict checks. The standard-C++ console tool
delegates to the public `upgradeIiscFile(inputPath, outputPath, limits)` API;
the existing storage adapter stays inside the file module. No GUI session is required.
See [IISC_UPGRADE_CLI.md](docs/IISC_UPGRADE_CLI.md) for usage and failure semantics.

## Content contract

- Authoring input: Bitmap image; Stored render content: iiPaintEngine RasterLayer; Initial behavior: Static layer
- Authoring input: iiPaintEngine brush; Stored render content: Committed ARGB pixels; Initial behavior: Static or keyframed raster asset
- Authoring input: Infinite raster paint; Stored render content: Committed ARGB pixels in touched world chunks; Initial behavior: Static sparse raster layer
- Authoring input: Decoded Camera RAW; Stored render content: Unsigned sensor samples plus calibration and capture metadata; Initial behavior: Import-side aggregate, not a document layer
- Authoring input: Stable Diffusion recipe; Stored render content: Typed generation settings plus exact workflow metadata; Initial behavior: Optional document metadata, never render content
- Authoring input: Vector path; Stored render content: M/L/Q/C/Z path commands with solid fill or stroke; Initial behavior: Static layer
- Authoring input: Raster keyframes; Stored render content: Frame-owned raster asset references; Initial behavior: Integer-frame hold sampling
- Authoring input: Vector keyframes; Stored render content: Frame-owned vector asset references; Initial behavior: Integer-frame hold sampling
- Authoring input: Video; Stored render content: `VideoAsset` owning constant-rate ARGB frames; Initial behavior: Typed `VideoLayer`, rational timing and source trim
- Authoring input: Motion graphics; Stored render content: Layer-local transform/opacity keys over any visual layer; Initial behavior: Hold, linear or smooth interpolation

Brush trajectories, dab sequences, and replay commands are never part of the
iiSharedCanvas format. iiPaintEngine rasterizes brush input immediately, and
iiSharedCanvas receives only the committed pixels. This keeps raster editing
compatible with iiPaintEngine's bitmap-only contract.

Native video and motion are editable, rendered and persisted in `.iisc` 1.6.
See [CANVAS_MEDIA.md](docs/CANVAS_MEDIA.md) for the complete model, examples,
limits and interchange boundaries.

## Camera RAW authoring data

`CameraRawData` is a format-neutral decoded Camera RAW aggregate. It separates
the sensor image, color profile, camera identity, lens identity, and capture
settings so an importer does not need to force manufacturer tags into a canvas
layer. `CameraRawSensorImage` supports one-to-32-bit unsigned CFA, monochrome,
or interleaved linear RAW samples in canonical row-pixel-plane order.

The sensor image can retain all eight TIFF-style orientations, an absolute
active area and default crop, indexed color channels, a repeating CFA pattern,
a row-column-plane black-level pattern, and scalar or per-plane white levels.
`CameraRawColorProfile` holds optional as-shot neutral coordinates and any
number of finite XYZ-to-camera calibration matrices. Camera, lens, exposure,
aperture, ISO, focal length, focus distance, and exposure compensation remain
independent metadata objects.

`cameraRawSampleAt`, `cameraRawChannelIndexAt`, `cameraRawBlackLevelAt`, and
`cameraRawWhiteLevelAt` provide bounds-checked access. CFA and black-level
patterns start at the active-area origin. `validateCameraRaw` checks dimensions,
sample counts and ranges, regions, pattern references, calibration cardinality,
and numeric metadata. File bytes, manufacturer-specific decoding, demosaicing,
noise reduction, tone mapping, RGB conversion, and implicit `RasterAsset`
creation are deliberately not performed by these data objects.

## Stable Diffusion generation metadata

`StableDiffusionMetadata` preserves typed generation parameters without making
an inference engine part of the canvas. It stores positive and negative
prompts, output extent, batch size, CLIP skip, and any number of sampling
passes. Each pass can retain its graph node id, seed, steps, CFG scale, sampler,
scheduler, denoise strength, and start/end step bounds. Model and VAE resources
retain role, name, hash, hash type, and URI; LoRA entries retain independent
model and CLIP strengths. Software identity, creation time, an unmodified
AUTOMATIC1111 parameters string, and namespaced extension values cover common
round-trip cases without flattening a multi-stage recipe into one sampler.

`parseStableDiffusionGenerationParameters` reads Stable Diffusion generation-
parameters text without making a producer or image codec part of the canvas
model. AUTOMATIC1111 is the reference-compatible producer, not the public type
identity. The parser keeps the complete source text, multiline positive and
negative prompts, and every ordered key/value pair, including duplicate and
future extension keys. JSON-
quoted values decode commas, colons, escapes, and Unicode for typed access;
`findStableDiffusionGenerationParameter` follows AUTOMATIC1111's last-value-wins behavior.
The common projection maps output size, batch and CLIP settings, base and Hires
sampler passes, checkpoint/VAE/Hires/refiner resources, software version, and
10-character SHA-256 prefixes. Unmapped settings remain unique generic extras,
while the raw infotext remains authoritative and byte-exact.
Floating-point fields use the privately bundled MIT-licensed fast_float 8.2.10
header so the Qt-free model can target macOS 12 without libc++'s macOS 26
floating-point `from_chars` requirement. Scientific notation and subnormal values remain
supported; overflow, underflow, non-finite values, trailing characters,
leading plus signs, and whitespace inside quoted numeric values are rejected.
The generation-parameters test exercises these boundaries under a comma-decimal
default locale as well as the normal parser fixtures.

The text format alone cannot prove which application wrote it. Parsing does
not fill `StableDiffusionMetadata::software`; a carrier adapter that has
verified producer information may set that provenance field explicitly.

The compatibility boundary follows AUTOMATIC1111's official
[`parse_generation_parameters`](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/infotext_utils.py),
including the three-field terminal-line test, default CLIP skip of 1, default
`Automatic` schedule, inherited Hires sampler/scheduler, and Hires step value
zero meaning the main step count. Its official
[image metadata implementation](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/images.py)
places this text in PNG `parameters` or an image-format metadata carrier such
as EXIF `UserComment`. The metadata parser accepts the extracted UTF-8 string
without a codec dependency. The bitmap adapter now extracts PNG text carriers;
it does not add Pillow or claim generic EXIF `UserComment` extraction.

ComfyUI `prompt` and `workflow` JSON are stored separately and byte-for-byte as
UTF-8 strings. This follows ComfyUI's distinction between the API execution
graph (`prompt`) and the UI-restoration graph (`workflow`); either may be
present independently. `extraPngInfo` preserves extension JSON under
non-reserved keys. Validation requires each graph to be a JSON object, each
extension value to be valid JSON, and keys to be unique, but it never executes
nodes, downloads models, or treats embedded metadata as trusted input.

The metadata belongs to the complete `Document`, not to a bitmap or vector
layer, because one workflow can produce or refine several canvas assets.
`validateStableDiffusionMetadata` validates it independently, while
`validate(Document)` enforces the format boundary. `DocumentEditor` can set or
clear the recipe atomically and upgrades a legacy document to format 1.2 when
metadata is first attached. Rendering ignores the recipe and therefore remains
pixel-identical with or without it.

## Video editing timeline data

`TimelineProject` is the application-neutral authoring model for a non-linear
video editor. It owns media sources and their original/proxy representations,
typed video/audio/subtitle/data streams, any number of sequences, typed tracks
and clips, transitions, effects and parameter automation, markers, bins, link
groups, and independent render profiles. This model is deliberately separate
from `Document::timeline`: the latter remains the compact integer-frame domain
for canvas layers, while a video project needs multiple time bases, media
references, audio sample timing, and delivery settings.

Time values are signed 64-bit ticks interpreted by an explicit positive
`TimelineTimeBase`. Frame rates are exact rationals, so sequence and delivery
settings may independently use 24, 30, 60, 24000/1001, 30000/1001, or
60000/1001 without persisted floating-point timestamps. Source video timing
separately retains constant- or variable-frame-rate mode, nominal/average/
minimum/maximum rates, and per-sample PTS, optional DTS, duration, keyframe,
byte offset, and byte size. Timecode counting, including drop-frame counting,
does not replace media timestamps. Media, nested-sequence, and generated clip
sources each supply a source time base. With no loop or time map, the rational
playback rate must exactly relate source duration to sequence duration; an
explicit time map is authoritative and therefore requires a unit playback rate.

Container and codec identifiers are open strings rather than closed enums.
Common technical fields cover container brands, MIME types and extensions;
codec profile, level, tag, implementation and bitrate; video extent, pixel
aspect, pixel format, chroma, scan, alpha and HDR color data; and audio sample
rate, layout, format and loudness. Ordered typed option lists preserve future
muxer, decoder, and encoder parameters without changing the public API.
Original, proxy, and optimized representations reuse logical stream ids only
when stream kind, time base, start, and duration are identical; switching a
representation can therefore change codec or resolution without changing a
clip's source-trim meaning.

`validateTimelineProject` fails closed on invalid rationals and numeric values,
duplicate identities or properties, missing references, stream/track kind
mismatches, invalid ranges and samples, automation order, transitions, and
render profiles. Visual clips require a sequence canvas, audio clips require a
mix sample rate/layout, transition alignment is checked against its adjacent
cut, and subtitle image cues must resolve representation attachments.
`TimelineEditor` is the validated structural mutation API for
sources, sequences, tracks, clips, and render profiles. It also changes FPS,
container, and video/audio codecs atomically; a rejected edit preserves both
the project and editor revision. An invalid rebind also preserves the existing
binding and revision instead of detaching the editor.

These timeline objects remain native authoring data, not a
sequence renderer or audio mixer. The separate `Video/VideoCodec.h` adapter
now probes, decodes and encodes canvas animation using an optional FFmpeg
runtime. `.iisc` 1.28 introduced an optional `TimelineProject` and document-owned media. Version 1.29 preserves exact clip and track time mappings and editable originals of rendered nested video; the caller supplies the renderer and both application-owned temporary paths. Canvas audio keeps the smaller `AudioTrackLayer` contract.

## Layered document, bitmap, vector and video interchange

The installed public API includes real byte/file import and export adapters:

- Content: Layered document; Import: OpenRaster PNG layers; PSD v1 8-bit RGB pixel layers, with names, order, visibility, opacity, offsets and supported blending; Export: PSD at frame zero; vectors as embedded PDF Smart Objects, bitmaps as pixel layers; native `.iisc` through `DocumentFile::create` or `encodeIisc`
- Content: Bitmap; Import: Qt readers: PNG, JPEG, BMP, TIFF, WebP, HEIC, JP2, icons and portable bitmaps; optional extended TGA/QOI/EXR/DPX/HDR/PCX/SGI, PSD composite and DDS; Export: Available Qt writers plus extended TGA/QOI/EXR/DPX/HDR/PCX/SGI; alpha matte and PNG text controls
- Content: Editable vector; Import: Solid SVG/SVGZ paths, shapes, transforms, linear/quadratic/cubic segments and arc conversion; Export: Native SVG/SVGZ; PDF with vector paths and separate bitmap drawing
- Content: Rasterized vector; Import: Explicit SVG/PDF page rasterization through an installed Qt plugin; Export: Bitmap/frame output at the canvas extent
- Content: Canvas animation; Import: FFmpeg local video/animation to a bitmap layer with frame-owned keys; Export: FFV1/Matroska, MP4/H.264 or HEVC, WebM/VP9, MOV/ProRes or Animation, AVI, GIF, APNG and other supported container/encoder combinations

`bitmapFormats()` and `videoCapabilities()` report actual runtime support,
separately for reading and writing. They do not promise every profile/subtype
or redistribute optional codecs. Imports return detached assets/documents;
insert imported values through `DocumentFile::edit` for immediate durable
updates. Exports never substitute for write-through document editing.

Conversions report losses such as alpha removal, reduced precision, stroke
outlining, rasterization, resampled video timing and omitted audio. Unsupported
SVG drawing features fail the complete editable import; they are not silently
dropped. Defaults protect existing exports and all working `.iisc` files.
Limits, codec deployment, supported SVG details and examples are specified in
[MEDIA_IO.md](docs/MEDIA_IO.md).

`importLayeredDocument(path)` and `decodeLayeredDocument(bytes)` return a
validated native document with separate bitmap layers, not one merged preview.
Unrepresentable layer semantics fail closed; supported ungrouping and omitted
metadata are reported as warnings. `layeredDocumentFormats()` lists only the
implemented subset readers and PSD writer. The installed `iisc-import input.ora output.iisc`
command creates a new immediately editable working file and refuses existing
destinations. See [LAYERED_IMPORT_CLI.md](docs/LAYERED_IMPORT_CLI.md),
[OPENRASTER_IMPORT.md](docs/OPENRASTER_IMPORT.md) and
[PSD_IMPORT.md](docs/PSD_IMPORT.md) for precise format and safety contracts.

`exportPsd(document, "/art/output.psd")` exports native frame zero, retaining
vectors as embedded vector PDF Smart Objects, names, order, visibility and
supported blending. Animation is intentionally reduced to its first frame.
Integer-translated bitmaps keep their pixels/offsets; other transforms/chunks
are baked into canvas-clipped pixel layers, with loss warnings.
`encodePsd(document)` returns bytes without filesystem I/O. Neither
mutates the native document, and file export refuses existing destinations by
default. See [PSD_EXPORT.md](docs/PSD_EXPORT.md) and
[PSD_EXPORT_CLI.md](docs/PSD_EXPORT_CLI.md). The strict PSD importer does not
yet import Smart Objects; keep `.iisc` as the complete editable master.

## Data access and structural editing

Every persisted field remains directly available through the public aggregate
types in `Document/Document.h`. Stable-id lookup helpers expose typed raster and
vector/video assets, sparse frames, exact keyframes, collection indices, and every
static or keyframed reference to an asset.

The ordered artwork stack holds `StaticBitmapLayer | StaticVectorLayer | DynamicBitmapLayer | DynamicVectorLayer` alternatives.
Each shares `LayerProperties` and owns its distinct named `content` type. Video
and conditioning retain specialized adapters, while validation
and `DocumentEditor` reject every cross-type asset reference. Bitmap layers may
hold only finite or chunked raster assets; vector layers may hold only native
vector assets; video layers reference one native video asset and add playback trim.
`LayerProperties::motion` animates every visual layer. `LayerProperties::frameRange` optionally stores an inclusive
`LayerFrameRange {firstFrame, lastFrame}`. Both boundaries belong to the layer;
an absent range means that the layer exists throughout the current document
timeline. A range limits rendering, not animation storage, so frame-owned
keyframes outside it remain valid and become effective again if the range is
later extended. `Document::frames` owns the sparse ordered frame records, and
every `Frame` directly owns its `{layerId, assetId}` keyframes. A frame may
therefore hold raster and vector keys together without either layer owning a
second keyframe collection. `KeyframedSource::frameIndices` is a derived
secondary index, not keyframe ownership: it contains the exact increasing set
of frames that own a key for that layer. Validation rejects every missing,
extra, duplicate, or out-of-order index entry.

`Frame::keyframes` uses canonical ascending `layerId` order. Exact lookup and
hold sampling therefore use binary search over the layer's derived owner-frame
index and the selected frame. Direct aggregate authors must update the frame
owners and derived index together and then call `validate`; `DocumentEditor`
and `decodeIisc` maintain both sides automatically.

`DocumentEditor` is the validated structural mutation API. It edits canvas
extent, frame rate/count, assets, layer properties/order/sources, keyframes, and
vector path collections. Successful operations keep the complete document
valid and increment a monotonic editor revision once. Rejected operations
return a typed code, path, and message without partially changing the document.
Asset renaming rewrites all references atomically; referenced asset removal is
rejected instead of cascading silently. An invalid rebind preserves the current
document and revision. `insertKeyframedLayer` inserts an animated layer and all
of its frame-owned keys as one validated commit. `setLayerFrameRange` sets or
clears the optional inclusive existence range atomically and upgrades an older
document to format 1.3 only when a range is committed. A rejected range restores
both the prior layer and format version. Shrinking `frameCount` is likewise
rejected if it would exclude an explicit layer boundary or a keyframe.

`CanvasItem::document()` exposes the bound raw document for C++ inspection.
`CanvasItem::documentEditor()` exposes the bound structural editor, while
`CanvasItem::editDocument()` is the preferred callback boundary because it
rerenders the current frame, repairs selection, and clamps the current frame
after a valid timeline shrink. Direct raw edits remain possible, but their
owner must call `refresh()` and validate the result.

Derived presentation adapters can capture `renderDocumentSnapshot()` on the
item's owner thread. It shares the renderer's detached `shared_ptr<const Document>`;
it never retains a writable file binding or schedules storage work. Frame, pan
and zoom changes reuse that value. Content edits, rebinding and artboard render
focus invalidate the current cache without changing earlier retained values.
The snapshot reflects `renderArtboardId` composition filtering, rather than an
unfiltered authoring export. An unbound, invalid or closed working-file owner
returns an empty pointer. Independent worker consumers must capture their frame
and any requested output region separately; this method does not render pixels.

See [docs/API.md](docs/API.md) for the complete data field, lookup, mutation,
failure, lifetime, and threading contracts.

## Bitmap display and editing

`BitmapEditor` binds to a raster asset by id and mutates that `RasterAsset`
directly. It supports individual pixels, rectangular ARGB patches, whole
`RasterLayer` replacement, clear, streamed brush/eraser input, dirty bounds,
and undo/redo. Brush input is rasterized immediately through iiPaintEngine;
only the resulting pixels live in the document. One brush gesture is one undo
operation. The initial history policy retains at most 32 full raster snapshots
for predictable behavior; patch-budget optimization remains a measured product
hardening task.

`ChunkedBitmapEditor` stores only touched chunks in an infinite canvas. Signed
world coordinates select canonical row/column chunks, missing chunks remain
transparent, and each brush gesture commits pixels with one sparse undo entry.
Camera movement changes the allocated world region on chunk boundaries without
moving existing chunks or converting the document into one monolithic bitmap.

`BitmapItem` is a `QQuickPaintedItem` display and input adapter. It can bind an
existing document raster asset or create an owned bitmap, renders ARGB pixels
without smoothing, supports zoom and pan, and routes mouse or explicit
pressure-bearing stroke calls into `BitmapEditor`. This displays one selected
raster asset; it is not the full-document canvas item. If another
owner mutates a bound document directly, the UI owner must call `refresh()` on
the GUI thread.

`CanvasItem` is the full-document Qt Quick boundary and is registered as
`SharedCanvas`. It is a `QQuickItem` whose worker renders only visible,
prefetched 512-texel tiles from an immutable document snapshot. Each visible document layer is an independent asynchronous render unit. The item retains
the isolated layer tiles as well as their deterministic bottom-to-top composite.
Qt Quick scene graph textures perform presentation: they present source-over
layers independently and use the composed tile fallback for blend modes that
require iiPaintEngine. They
also perform smooth scaling, pan, and zoom on the active graphics
backend instead of repainting a canvas-sized `QQuickPaintedItem` surface. A host can select a raster document layer and
paint or erase it in document coordinates while every surrounding raster and
vector layer remains visible. The item inverts the selected layer transform
before committing pixels and exposes selected-layer undo/redo.

`createRasterDocument()` creates and selects one transparent raster layer for a
product host that needs an immediately editable canvas. The authoring surface
also exposes the brush spacing and feature toggles, three-point pressure curve,
pressure-to-opacity switch, stabilizer strength, tool mode, live-stroke state,
stroke count, and mouse/tablet input state. Whole-raster replacement accepts an
iiPaintEngine `RasterLayer` directly, so image import does not require a
temporary bitmap file. Model edits still commit atomically on the GUI owning
thread, but frame changes, edits, and `refresh()` schedule coalesced background
layer-tile rendering. `rendering`, `renderCompleted`, `residentTileCount`,
`residentLayerTileCount`, `gpuAccelerated`, and `graphicsBackend` expose that
runtime state. Camera-only
changes update the GPU scene transform immediately and request only missing
prefetch tiles; they do not advance the document presentation revision.

`createInfiniteRasterDocument()` creates the sparse equivalent with a small
initial allocated region. `ensureInfiniteCanvasRegion()` grows that region
outwards on chunk boundaries as the host camera reveals new world space. The
item exposes the allocated world origin and reports each side's growth so a
consumer can resize its visual surface without a visible camera jump.

## Native vector editing

`VectorEditor` binds to a vector asset by id and resolves that stable identity
for every operation. It creates, inserts, reorders, and removes paths; edits the
vector viewport and fill/stroke paint; and works on native path commands without
rasterizing them. Linear segments use `appendLineTo`, while quadratic and cubic
Bezier segments use `appendQuadraticBezierTo` and `appendCubicBezierTo`.
`setAnchorPoint` moves the endpoint of M/L/Q/C commands and `setControlPoint`
addresses the one quadratic or two cubic control points.

Every command edit is performed on a path copy and committed through the
validated `DocumentEditor` replacement boundary. Non-finite coordinates,
missing paint, invalid stroke widths, missing assets, wrong content kinds, and
out-of-range indices therefore fail without partially changing the document or
advancing `revision()`. `ClosePath` has no editable anchor, and direct batch
mutation remains available through the public aggregate followed by
`validate(document)`. The editor owns no hidden geometry, input trajectory, or
serialized history.

## Mixed frame rendering

`renderFrame(document, frame)` validates the complete document, resolves static
or hold-sampled raster/vector assets, rasterizes native M/L/Q/C/Z vector paths,
applies the complete iiPaintEngine affine matrix, clips to the document extent,
and composites visible layers bottom-to-top. Source-over, multiply, screen, and
overlay use iiPaintEngine composition semantics. Destination-out remains a
brush/eraser operation and is rejected as a document layer blend mode.

The CPU vector path uses deterministic 4x4 coverage sampling, even-odd fills,
and round stroke footprints. Raster requests retain nearest sampling by default;
`RasterSampling::Smooth` enables alpha-correct bilinear enlargement and antialiased
reduction. `CanvasItem` defaults to smooth presentation with physical-display-aware
LOD; `smoothRendering = false` restores pixel inspection. See
[raster sampling](docs/RASTER_SAMPLING.md). A singular transform has an empty footprint. The
renderer returns a transparent frame for a valid document with no layers and
fails closed for invalid documents or out-of-range frames.

`renderFrameLayerTiles` renders one selected document layer without lower-layer
pixels. `renderFrameLayers` validates once and returns every layer in stable
document order with visibility, opacity, and blend metadata; `composeFrameLayers`
performs the separate deterministic composition step. A present layer
`frameRange` includes both `firstFrame` and `lastFrame`; outside that range the
isolated layer keeps its identity and order but reports `visible == false`,
allocates no tiles, and contributes nothing to composition. An absent range
means the layer is eligible for the whole timeline.
`renderFrameRegion` renders one world region into an explicitly bounded output
extent. `renderFrameTiles` renders a request batch as a compatibility
convenience built on that layer boundary.
`AsyncFrameRenderer` validates each immutable request snapshot exactly once on
the thread pool before dispatching any layer worker. An invalid snapshot returns
that preflight error without producing partial layer output; a valid snapshot
assigns layer work to a bounded number of global thread-pool workers and retains
both the isolated batch and its composite. LOD output dimensions may be
smaller than the world region, so a tens-of-thousands-pixel canvas never needs
a canvas-sized display allocation. Sparse chunks are culled before temporary
surfaces are created, and native vector paths rasterize directly into the tile
output instead of allocating their full viewport.

## Durable `.iisc` format

`encodeIisc()` and `decodeIisc()` round-trip every version 1 document field in
a canonical little-endian binary container. Its 32-byte header carries the
format version, exact payload size, and CRC-32 checksum. Raster payloads select
raw ARGB32 or canonical run-length ARGB32, whichever is smaller. Native vector
commands and keyframe references remain native data and are never silently
rasterized.

Version 1.1 adds finite/infinite canvas mode, an allocated world origin, a
power-of-two chunk size, and canonical sparse raster assets. Version 1.0 files
continue to decode as finite canvases at origin zero.

Version 1.2 appends optional Stable Diffusion generation metadata after the
ordered layer stack. Version 1.0 and 1.1 containers remain readable and
canonical; they decode without generation metadata. Version 1.2 preserves
typed prompt/sampler/model fields, raw ComfyUI graphs, and extension values
without affecting layer rendering.

Decoding exposes the complete public `Document` aggregate rather than an opaque
file handle. Consumers can enumerate bottom-to-top `Layer` variants, distinguish
the four concrete bitmap/vector layer types, and inspect identity, name, visibility,
opacity, transform, blend mode, static references, and sparse frames that
directly own animated layer references.
Image/pixel assets expose `RasterLayer` dimensions
and ARGB pixels; native shape assets expose their viewport, ordered paths,
M/L/Q/C/Z commands and control points, fill, and stroke. See `docs/API.md` for
field-level traversal and validated mutation examples.

The reader checks the full container checksum before parsing, validates UTF-8,
rejects future versions, unknown tags, truncation, trailing bytes, and
non-canonical raster records, and enforces configurable byte, pixel, string,
metadata-entry, asset, layer, path, command, and keyframe limits before
allocation. The binary
container has no archive entry paths, so ZIP path traversal is structurally
absent from the canonical codec. The separate OpenRaster importer uses libzip
and validates foreign entry paths without extracting them.

## Dependency

The direct project dependencies are iiPaintEngine 0.5.4, SQLite 3.26 or newer,
zlib 1.2.9 or newer, and libzip 1.7.3 or newer (CMake target `libzip::zip`).
SQLite is a private implementation dependency for durable working files;
[the review](docs/DEPENDENCIES.md) covers maintenance, public-domain licensing,
footprint, and platform packaging. The API minimum does not pin an old runtime.
zlib supplies SVGZ/PSD compression and PNG integrity checks; libzip supplies
bounded OpenRaster ZIP reads. Optional FFmpeg/ffprobe executables are supplied
by the application; this package neither downloads nor bundles them. Their
maintenance, configuration-dependent licensing and footprint are reviewed in
[DEPENDENCIES.md](docs/DEPENDENCIES.md).
iiPaintEngine's exported CMake
target supplies the standard-C++23 raster types, rasterizer, blend modes and transforms.
iiSharedCanvas explicitly requests Qt Core/Gui/Qml/Quick for its existing adapters. `AsyncFrameRenderer` uses
Qt Core `QPromise`, `QFutureWatcher`, and `QThreadPool`; `CanvasItem` uses the
public Qt Quick scene graph texture API. These are already-supplied Qt targets,
so these rendering features add no further package discovery or runtime.

[Adobe DNG 1.7.1](https://helpx.adobe.com/camera-raw/desktop/dng-and-file-formats/digital-negative.html)
is used only as a public semantic reference for common RAW concepts; this
module is not a DNG reader or writer and makes no DNG-compliance claim.
[LibRaw](https://github.com/LibRaw/LibRaw) was reviewed for proprietary
camera-file decoding. Its active camera support and LGPL-2.1/CDDL-1.0 dual
license make it a suitable future decoder adapter, but no decoder was requested
here, so its native dependency and distribution surface are not added to the
core package.

[ComfyUI workflow metadata](https://docs.comfy.org/development/api-development/workflow-metadata),
the [Workflow API format](https://docs.comfy.org/development/api-development/workflow-api-format),
and ComfyUI's
[metadata-writing implementation](https://github.com/Comfy-Org/ComfyUI/blob/master/comfy_api/latest/_ui.py)
define the compatibility reference for `prompt`, `workflow`, KSampler inputs,
and extension metadata. Metadata is retained as exact JSON text because graph
nodes and extension payloads are intentionally open-ended.
[nlohmann/json 3.12.0](https://github.com/nlohmann/json) was reviewed: it is an
actively maintained MIT-licensed single-header JSON library, but introducing
its package and install surface solely for syntax checking would expand the
fixed dependency set. The core therefore uses a bounded standard-library JSON
syntax validator and never parses into a graph model, re-emits, normalizes, or
executes the preserved graphs.

AUTOMATIC1111's
[infotext parser](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/infotext_utils.py),
[generation writer](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/processing.py),
[image metadata carriers](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/images.py),
and [checkpoint hash implementation](https://github.com/AUTOMATIC1111/stable-diffusion-webui/blob/master/modules/sd_models.py)
were reviewed as the compatibility reference. The implemented parser is a
small standard-library text reader; no AUTOMATIC1111 runtime, Python package,
model code, or image codec becomes a dependency.

## Build and test

~~~sh
cmake --fresh --preset dev
cmake --build --preset dev
ctest --preset dev
~~~

The equivalent explicit commands are:

~~~sh
cmake --fresh -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j4
ctest --test-dir build --output-on-failure -j4
~~~

iiPaintEngine is discovered from CMAKE_PREFIX_PATH or, for the local developer
layout, from $HOME/.local/SDK/iiPaintEngine.
The generated library records the selected iiPaintEngine runtime directory and
the standard sibling-install fallback so Debug, Release, and installed
consumers resolve the same engine binary.
The small `ok()` inspectors on frame-render and IISC codec result aggregates
are header-inline. Windows shared-library consumers therefore do not depend on
an unexported member symbol when inspecting a result returned by an exported
operation.

The current C++ package version is 0.42.0 with SOVERSION 0.42. The legacy CMake
package matches exact versions; Native accepts compatible patches within the
same minor version. Consumers must rebuild against 0.42 to use the current editor
layouts. The canonical snapshot model is version 1.32;
1.0 through 1.5 compatibility is tested with fixed legacy goldens. Working-file
schema 2 has its own SQLite header and application id and can read schema 1.

For a tested host install, including an installed-package consumer check:

~~~sh
./install.sh
~~~

## Four layer/content types (0.28.0)

Artwork has four concrete layer types: `StaticBitmapLayer`, `StaticVectorLayer`,
`DynamicBitmapLayer`, and `DynamicVectorLayer`. Each owns its corresponding
`StaticBitmapContent`, `StaticVectorContent`, `DynamicBitmapContent`, or
`DynamicVectorContent`. Static content references one asset; dynamic content
indexes frame-selected assets, including a different complete bitmap or vector
payload on every frame. Timing conversions replace the actual variant
alternative atomically. See [FOUR_LAYER_TYPES.md](docs/FOUR_LAYER_TYPES.md).

`layerKind(layer)` returns an optional containing one of exactly four artwork
kinds. Native video reports dynamic bitmap identity. Specialized spatial
conditioning keeps its role; nonspatial IP-Adapter tensors report no visual kind.
Native 1.19 persists explicit type tags and rejects mismatched content. Existing
1.0–1.18 documents load into the four types and retain canonical legacy bytes.

## Source layout

Public headers and their implementations share module directories under
`src/`. The source tree does not maintain a separate `include/` directory;
installed packages still place public headers under the platform-standard
include prefix.

~~~text
src/
  iiSharedCanvas.h
  Bitmap/
    BitmapEditor.h
    BitmapEditor.cpp
    ChunkedBitmapEditor.h
    ChunkedBitmapEditor.cpp
  Camera/
    CameraRaw.h
    CameraRaw.cpp
  Document/
    Document.h
    Document.cpp
    DocumentEditor.h
    DocumentEditor.cpp
  Metadata/
    StableDiffusionGenerationParameters.h
    StableDiffusionGenerationParameters.cpp
    StableDiffusionMetadata.h
    StableDiffusionMetadata.cpp
  QtAdapter/
    AsyncFrameRenderer.h
    AsyncFrameRenderer.cpp
    BitmapItem.h
    BitmapItem.cpp
    CanvasItem.h
    CanvasItem.cpp
  Render/
    FrameRenderer.h
    FrameRenderer.cpp
  Serialization/
    IiscCodec.h
    IiscCodec.cpp
  Validation/
    Validation.h
    Validation.cpp
  Vector/
    VectorEditor.h
    VectorEditor.cpp
~~~

## Minimal model usage

~~~cpp
#include <iiSharedCanvas.h>

using namespace iiSharedCanvas;

Document document;
document.extent = {1920, 1080};
document.timeline = {{24, 1}, 48};
document.assets.emplace_back(
    RasterAsset{"frame-0", makeRasterLayer(1920, 1080)});
document.layers.emplace_back(DynamicBitmapLayer{
    {"paint", "Paint", true, 1.0, {}, RasterBlendMode::SourceOver},
    DynamicBitmapContent{KeyframedSource{{0}}},
});
document.frames.push_back({0, {{"paint", "frame-0"}}});

if (!validate(document).ok()) {
    // Reject before serialization or rendering.
}

BitmapEditor editor(document, "frame-0");
editor.setPixel(10, 10, 0xffffcc00U);
editor.beginStroke({20.0, 20.0}, 1.0);
editor.continueStroke({80.0, 40.0}, 1.0);
editor.endStroke({80.0, 40.0}, 1.0);

const FrameRenderResult frame = renderFrame(document, 0);
if (!frame.ok()) {
    // Reject the frame and surface frame.message to the host.
}

const IiscEncodeResult encoded = encodeIisc(document);
const IiscDecodeResult decoded = encoded.ok()
    ? decodeIisc(encoded.bytes)
    : IiscDecodeResult{};
~~~

For Qt Quick hosts, call `registerIiSharedCanvasQmlTypes()` before loading the
engine and import `iiSharedCanvas 1.0`. `Bitmap` is the isolated selected-asset
item and `SharedCanvas` is the mixed-document item. Product QML must continue
to use LVRS for the application UI; this library provides canvas items, not a
second UI framework.

`iiSharedCanvas.BitmapItemRender` performs an offscreen real render and writes
`build/test-output/bitmap-item.png`. Pixel assertions verify the original and
edited ARGB values as well as nearest-neighbor zoom.
`iiSharedCanvas.FrameRenderer` uses exact pixel assertions for mixed static and
frame-owned keyframed raster/vector output, transforms, opacity, clipping, and every
supported layer blend mode.
`iiSharedCanvas.CanvasItemRender` constructs `SharedCanvas` through a real QML
engine, verifies frame switching, external refresh, selected raster painting,
inverse-transform input, and undo, and writes
`build/test-output/shared-canvas-item.png`.
`CanvasItem::renderArtboardId` optionally restricts the rendered composition to one
native artboard while retaining the editable document and workspace coordinates.
The empty value renders the complete document; an unknown ID presents transparency.
The source document, revision, selection and undo remain unchanged by focus.
The dedicated `iiSharedCanvas.CanvasItemArtboardFocus` pixel test covers overlapping
artboards and loose layers, frame changes, painting, undo and stale render rejection.
See [ARTBOARD_PRESENTATION.md](docs/ARTBOARD_PRESENTATION.md) for the public contract.
With `IISHAREDCANVAS_VERIFY_GPU=1` on a windowed platform, the same executable
also requires a hardware Qt Quick backend and verifies a captured scene-graph
tile image; the normal offscreen CTest does not claim hardware execution.
`iiSharedCanvas.IiscCodec` verifies canonical byte-identical round-trip,
fixed 1.0 through 1.2 golden containers emitted by package 0.2.0,
frame-by-frame rendered-pixel identity, corruption and future-version failure,
UTF-8, tag, trailing-data, and allocation-limit enforcement.
`iiSharedCanvas.InfiniteCanvas` verifies signed chunk addressing, camera-driven
region growth, sparse paint, rendering, undo/redo, canonical 1.1 persistence,
1.0 finite migration, and the Qt adapter's exact growth margins.
`iiSharedCanvas.AsyncFrameRenderer` verifies a 65,536 by 49,152 sparse and
native-vector document through bounded 128 by 128 LOD output, immutable worker
snapshots, and owner-thread completion.
`iiSharedCanvas.CameraRaw` verifies CFA, monochrome, and linear sample layouts;
active-area anchored patterns; calibration and metadata validation; and
bounds-checked sample, channel, black-level, and white-level access.
`iiSharedCanvas.StableDiffusionMetadata` verifies typed prompt, sampling,
resource, and LoRA fields; strict ComfyUI JSON; duplicate keys; invalid numeric
settings; canonical 1.2 round-trip; legacy 1.1 preservation; and metadata
allocation limits.
`iiSharedCanvas.StableDiffusionGenerationParameters` verifies official infotext splitting and
defaults, multiline prompts, quoted and escaped values, Hires projection,
resource/hash compatibility, duplicate and future fields, malformed input,
canonical UTF-8, and byte-exact format-1.2 round-trip.

## Documents

- docs/OPENRASTER_IMPORT.md and docs/PSD_IMPORT.md define layer-preserving
  import subsets, safety limits, unsupported features and metadata handling.
- docs/LAYERED_IMPORT_CLI.md defines the installed file-to-file converter.
- docs/API.md defines Camera RAW and Stable Diffusion metadata objects, public
  document data ownership, stable-id lookup, validated mutation, failure,
  lifetime, revision, and threading contracts.
- docs/BLUEPRINT.md defines ownership, dependency direction, milestones, and
  completion gates.
- docs/FORMAT.md defines the implemented canonical `.iisc` binary contract.
- AGENTS.md fixes the engineering rules that future changes must preserve.

## Editable timeline exchange

`exportTimelineInterchange` and the installed `iisc-export-timeline` CLI create
a new directory with legacy XML (Premiere/Resolve), FCPXML (Final Cut Pro),
separate layer-state PNGs and `source.iisc`. Native layers remain independent
tracks/lanes and every hold-key interval remains a clip with exact timing.
This is an XML import workflow, not a native `.iisc` plug-in. Vector geometry
and spatial transforms are projected into clip pixels; the native snapshot
retains full editability. See [the contract](docs/TIMELINE_INTERCHANGE.md) and
[CLI usage](docs/TIMELINE_INTERCHANGE_CLI.md).

## Persisted audio timeline

`Document::audioAssets` embeds signed PCM16 mono/stereo samples, and
`Document::audioTracks` stores independent `AudioTrackLayer` values with named
clips, frame positions/durations, sample-accurate source trims, mute and gain.
Use `importAudioWav` to read a bounded WAV, then validated `DocumentEditor`
operations to attach it. Native `.iisc` 1.4 and synchronous working files preserve
all PCM and edits; visual rendering remains independent of audio playback.
`exportTimelineInterchange` exports PNG/WAV media and both XML dialects for
Premiere Pro, Final Cut Pro and DaVinci Resolve. Details and examples are in
[AUDIO_TIMELINE.md](docs/AUDIO_TIMELINE.md).

## License

SPDX-License-Identifier: Apache-2.0

The code and documentation written by iiSharedCanvas are distributed under the Apache License 2.0 (`Apache-2.0`). The full terms follow [LICENSE](LICENSE). This choice matches the `Apache-2.0` license of the iiPaintEngine public dependency.

Third-party code, libraries, tools, and models retain their respective licenses and copyright notices, and this repository's license does not replace them. Existing dependency and distribution-related notices are
Follows [NOTICE.md](NOTICE.md)and the [dependency review](docs/DEPENDENCIES.md).

### SDK installation layout

The checkout is `Workspace/SDK/iiSharedCanvas`. Both direct CMake configuration
and `./install.sh` default to `~/.local/SDK/iiSharedCanvas`; iiPaintEngine is
resolved from the sibling SDK installation. `IISHAREDCANVAS_INSTALL_PREFIX`
and `IISHAREDCANVAS_IIPAINTENGINE_PREFIX` retain explicit custom paths. The
installer regenerates build and consumer CMake caches after checkout moves.
The installer preserves caller `CMAKE_PREFIX_PATH` entries for both the fresh
SDK configuration and the installed-package consumer. Entries may use semicolon
or Unix colon separators, including paths containing spaces. Supply the pinned
libzip installation prefix through this variable when it is outside standard
package locations. `iiSharedCanvas.InstallScript` tests the default and custom
installation prefix and external dependency-prefix forwarding.

Public headers resolve the generated visibility header as
`iiSharedCanvas/Export.h`. The exported include directories support this
qualified path alongside the existing short public includes. This prevents
collisions when another installed SDK also exports an `Export.h`. Both the
public API compile test and installed consumer put an unrelated `Export.h`
first in the include search path as a regression check.

On macOS, the installed CMake target also supplies its runtime search path when
`LIBRARY_PATH` makes the package an implicit linker directory. The installer
builds its consumer with that condition and runs it without `DYLD_LIBRARY_PATH`
or `DYLD_FALLBACK_LIBRARY_PATH` to verify normal package loading.

## File authorship (0.10.0)

`Document::authorship` is an iiFileProvider 0.2 `Authorship` value. Select the
current editor with `DocumentEditor::setFileAuthor(author)` before editing.
Structural, vector, bitmap, chunked-bitmap and audio changes synchronously refresh
its cached JSON dump; no-op and rejected operations preserve it. `DocumentFile`
commits the changed content and an independent authorship record in the same
SQLite transaction before returning, including raw `edit` callbacks. There is no
autosave timer or whole-document snapshot dump in the working-file path.

Native snapshots use `.iisc` 1.20. Legacy 1.0–1.19 files remain readable and are
upgraded on the first accepted change. Undo/cancel of already committed pixels
is itself a recorded change. Detached public aggregates have no observers; use
editors or `recordDocumentChange` after a direct detached mutation. File-bound
mutable edits must use `DocumentFile::edit`. Loaded profiles never become the
current editing identity automatically. Credentials are excluded from all file
metadata; the ledger is attribution data, not proof of ownership or login.

The installer accepts `QT_PREFIX_PATH` (the external Qt 6.8.3 macOS prefix by
default) so clean builds and installed consumers do not rely on an old Qt cache.

<a id="파일-저장-소유권"></a>

## File storage ownership

Since 0.10.1, actual file CRUD, SQLite connections, transactions, partial BLOB writes, and backups are delegated to iiFileProvider 0.5. DocumentFile owns the canvas schema, format validation, editing state, and conflict decisions. The existing `.iisc` file format and immediate-application behavior are retained. The dependency is iiSharedCanvas → iiFileProvider, with no reverse reference.

## ControlNet semantic segments (0.13.0)

`SemanticSegmentLayer` owns validated region identities, an explicit semantic
taxonomy and ControlNet settings. Static and dynamic identity masks share the
existing timeline. `renderSemanticControlMap` produces exact class colors, labels
and region geometry while ordinary artwork rendering excludes conditioning layers.
See [the complete object and persistence contract](docs/SEMANTIC_SEGMENT.md).

## Full-body, hands and dense facial Pose (0.14.0)

`PoseAsset` / `PoseLayer` own 590 anchors per person, including 523 facial anchors,
with sparse weighted expression targets, static/dynamic sources, exact native
persistence and explicit OpenPose projection. See [the pose contract](docs/POSE.md).

## Depth ControlNet (0.15.0)

`DepthLayer` stores static or dynamic normalized proximity fields: 0 is empty
black space, 1 is white camera contact. Binary64 native samples, exact editing,
grayscale control output and persistence are described in [DEPTH.md](docs/DEPTH.md).

## Line Art ControlNet (0.16.0)

`LineArtLayer` references static or dynamic native ink-coverage fields. Zero is
white background, one is full black ink; intermediate coverage preserves soft
contours. See [LINE_ART.md](docs/LINE_ART.md) for editing, output and persistence.

## Canny and Scribble line controls (0.17.0)

`CannyLayer` and `ScribbleLayer` own typed binary edge/stroke sources, with
white lines on black control maps. `isLineControlNetLayer` identifies these
alongside Line Art. See [BINARY_LINE_CONTROL.md](docs/BINARY_LINE_CONTROL.md).

## MLSD line-segment control (0.18.0)

`MlsdAsset`/`MlsdLayer` retain editable straight segments, confidence and enabled
state. Static/dynamic vector sources render white lines on black control maps.
See [MLSD.md](docs/MLSD.md) for coordinates, editing and persistence.

## Normal-map control (0.19.0)

`NormalMapSample`, `NormalMapAsset` and `NormalMapLayer` preserve per-pixel
signed XYZ unit normals and explicit missing samples. Static/dynamic bitmap
layers provide RGB previews and independent channel-order/Y-axis export options.
See [NORMAL_MAP.md](docs/NORMAL_MAP.md) for the basis, editing and persistence.

## Shuffle control (0.20.0)

`ShuffleColor`, `ShuffleAsset` and `ShuffleLayer` retain prepared RGB conditioning
images as static/dynamic bitmap layers. `makeShuffleAsset` builds prepared pixels
from an explicit normalized remapping field with bilinear sampling. Rendering is
deterministic and never reshuffles stored content. See [SHUFFLE.md](docs/SHUFFLE.md).

## Tile control (0.21.0)

`TileColor`, `TileAsset` and `TileLayer` preserve spatial RGB reference images
for local-context/detail conditioning. Static/dynamic bitmap layers support
whole-image and bounded native-region exports without implicit resizing or wrapping.
See [TILE.md](docs/TILE.md).

## Reference control (0.22.0)

`ReferenceAsset` and `ReferenceLayer` retain RGB reference images together with
Attention, AdaIN or Attention+AdaIN mode and style fidelity. Static/dynamic bitmap
sources and reference settings survive native persistence. Export returns image
and settings to a consuming inference adapter. See [REFERENCE.md](docs/REFERENCE.md).

## IP-Adapter image embeddings (0.23.0)

`IpAdapterAsset` owns actual float32 conditional/unconditional image embeddings,
with encoder/adapter provenance and explicit pooled, hidden-state or projected-token
stage. `IpAdapterLayer` selects static or dynamic states. The four bitmap/vector
artwork kinds remain the four bitmap/vector kinds; nonspatial conditioning has
no visual `LayerKind`. Export passes typed tensors to an inference consumer without
encoding or projection. See [IP_ADAPTER.md](docs/IP_ADAPTER.md).

## Detailed ControlNet parameters (0.24.0)

All 12 conditioning types expose typed layer/object snapshots through
`getControlNetParameters` and `DocumentEditor::controlNetParameters`.
`setControlNetParameters` applies one layer and all unique source states atomically;
`patchControlNetSettings` edits selected common fields without replacing the others.
Detailed fields, output options, ownership and rollback rules are documented in
[CONTROLNET_PARAMETERS.md](docs/CONTROLNET_PARAMETERS.md). Native model is now 1.20 (explicit layer types and layer appearance).

Bitmap processing and native brush settings are documented in [BITMAP_PROCESSING.md](docs/BITMAP_PROCESSING.md).

## Per-frame dynamic content (0.27.1)

Dynamic bitmap and vector layers can hold different native pixels and paths at
every integer frame. `DocumentEditor::setDynamicFrameContent` atomically appends
a fresh raster/vector asset and inserts or replaces its exact-frame key. A fresh
asset id prevents other frames or layers from being overwritten. Supply a key
at each frame for frame-by-frame content; sparse keys retain hold sampling.
Snapshot and working-file persistence keep all states in native format 1.20.
See [DYNAMIC_FRAME_CONTENT.md](docs/DYNAMIC_FRAME_CONTENT.md) for authoring,
independent editing, persistence and verification.

## Artboards (0.27.0)

One `.iisc` document can hold multiple independent artboards with different sizes,
positions, backgrounds and owned layer stacks. `DocumentEditor` supports creation,
rename, move/resize, reorder, independent duplication, deletion and layer reparenting.
Owned artwork uses local coordinates and clips to its board. `renderFrame` displays
the complete workspace; `renderArtboard` renders one board. Snapshots and working
files preserve all artboards in native format 1.20. See [ARTBOARDS.md](docs/ARTBOARDS.md)
for coordinate, composition, persistence and export contracts.

The four-type model was introduced in package 0.28.0 and remains in 0.31.0; migration details and typed
content examples are in [FOUR_LAYER_TYPES.md](docs/FOUR_LAYER_TYPES.md).

Native layer composition in 0.30.0 adds a persistent `LayerAppearance`, 27 blend modes, pixel/vector/filter masks, ordered non-destructive effect and color-adjustment stacks, clipping chains and split Blend If. The native model is IISC 1.20. See [Layer compositing](docs/LAYER_COMPOSITING.md) and [the evidence comparison](docs/PHOTOSHOP_LAYER_COMPARISON.md) for semantics, verification and the exact Photoshop/interchange boundaries. The GUI adapter now declares Qt dependencies directly; iiPaintEngine 0.5.1 remains a standard-C++23 bitmap library.

`DocumentFile::readRevision(path, revision)` inspects the committed working-file revision through a read-only iiFileProvider connection without adopting an authoring document or changing journal mode. Errors preserve the output; serialized IISC snapshots have no stored revision. Storage/schema inspection does not validate the document payload.

### Native working-file tiles and agent interface (0.35.0)

The Qt-free Native package stores editable bitmap pixels in independently checked tiles (private working storage v2), using canonical IISC 1.29 and reading earlier snapshots and v1 working files. `DocumentFile::readStorageInfo`, `storageVersion`, and `upgradeStorage` expose inspection and explicit migration. The installed `iisc-working inspect|verify|upgrade-storage PATH` CLI emits JSON and supports a source-preserving `--dry-run`. See [the storage contract](docs/WORKING_FILE_TILES.md) for integrity, limits, compatibility, and the remaining full-draft cost of general edits.

Owned linked canvases, detached document information, last-edit toggles, and raster changes that reapply settings from original pixels are described in [document asset control](docs/DOCUMENT_ASSET_CONTROL.md). A linked asset contains an independent document copy; moving the parent file does not depend on an external path. The 0.41 ABI requires consumers to rebuild.

Image and canvas operations include reversible crop and resize, document cloning,
alpha and content bounds, rational pixel aspect, and document transform plans.
The two resampling modes and arbitrary rotation currently reject some content
configurations; see [image and canvas operations](docs/IMAGE_CANVAS_OPERATIONS.md)
for the supported scope and remaining limitations.

<!-- workspace-docs:readme:start -->
## Documentation entry points

- Human overview: this English `README.md`.
- Agent instructions: [AGENT.md](AGENT.md).
- Human documentation: [documentation index](docs/README.md).
- Structured agent documentation: [agent index](docs/agent-index.json).
<!-- workspace-docs:readme:end -->

## Named selections and layer relationships

Native documents preserve named, sparse selection channels, nested pass-through or isolated groups, undirected layer links, and inherited layer/group locks in IISC 1.24. Publish a modified `Document::relations` value through `DocumentHistory::setSelectionLayerRelations` to validate and record it as one undoable change. `LayerQueryIndex` checks document revision before returning ordered results. Python `CanvasDocument` exposes the same state and history. See [selection and layer relationships](docs/SELECTION_LAYER_RELATIONSHIPS.md) for composition, editing and limitations.

IISC 1.25 adds editable solid, gradient and document-owned pattern fills,
group-backdrop adjustments, bounded layer styles, mask operations and detached
layer/composite slices. C++ and Python use the same document history and CPU
renderer. See [layer content operations](docs/LAYER_CONTENT_OPERATIONS.md) for
the effect algorithms, unsupported combinations and resource limits.

IISC 1.26 stores exact symbolic Boolean shape expressions with their original
Bezier operands and transforms; raster previews sample the expression. Layer
ordering, alignment, distribution, verified merge and full-timeline flatten
are available in C++ and Python with undo/redo. See [layer editing operations](docs/LAYER_EDIT_OPERATIONS.md)
for contracts, export limits, asset ownership and merge verification.

Channel and exchange operations provide aligned image and channel blending,
selected and merged frame composites, CSS declarations with explicit losses,
and standalone SVG with editable vector paths or embedded raster fallback.
The native Python API can publish image edits and named selections through
document history. See [channel and exchange contracts](docs/CHANNEL_EXCHANGE.md).

The optional `iiSharedCanvas::Gui` adapter converts native rendered regions and
iiGUI editor input into detached presentation and pointer values. An LVUI
`NativeView` example and its ViewModel show the composition; applications
still own editing, scheduling, and view publication. See the
[presentation contract](docs/NATIVE_CANVAS_PRESENTATION.md). Native PNG
encoding and decoding retain bounded Unicode text metadata; see
[PNG text metadata](docs/NATIVE_PNG_TEXT.md). These additions do not complete
the removal of the legacy Qt API or replace all of its features.

The native extended bitmap path also reads and writes QOI without an external
process; see the [QOI contract](docs/NATIVE_QOI.md).

Source-video frame plans preserve the shared decoded `VideoAsset`, expose bounded C++ and Python APIs, and publish insertion, duplication or deletion as one undoable transaction. See [source-video frame edits](docs/VIDEO_SOURCE_FRAME_EDITS.md); per-frame pixel painting is still pending.

Layer-based slice identities and bounded automatic-slice layout are available
through the native C++ and Python contracts. See [the slice specification](docs/LAYER_BASED_SLICES.md)
for persistence, exchange limitations and the remaining application work.
