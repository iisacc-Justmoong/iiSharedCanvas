#include <iiSharedCanvas>

#include <algorithm>
#include <filesystem>
#include <iostream>
#include <string_view>

using namespace iiSharedCanvas;

namespace {
int failures = 0;

// A failed assertion leaves the other independent contracts observable.
void expect(bool value, std::string_view message)
{
    if (!value) { ++failures; std::cerr << message << '\n'; }
}

// The test owns both pixels and identities; no external document is accessed.
Document sample()
{
    Document d;
    d.extent = {2, 2};
    d.assets.emplace_back(RasterAsset{"pixels", makeRasterLayer(2, 2, 0xff123456)});
    d.layers.emplace_back(StaticBitmapLayer{{"layer", "Layer"}, StaticSource{"pixels"}});
    return d;
}

// Saving and editing a detached relation must preserve its layer independently.
void memoryAndFormat()
{
    auto d = sample();
    const auto originalPixels = renderFrame(d, 0).pixels.pixels;
    auto relations = d.relations;
    relations.slices.push_back({"slice", "layer"});
    DocumentHistory history(d);
    expect(history.setSelectionLayerRelations(relations).changed, "create a layer-based slice");
    expect(!d.relations.empty() && d.relations.slices == relations.slices, "slice belongs to document relationships");

    const auto encoded = encodeIisc(d);
    expect(encoded.ok(), "encode a document with a slice");
    const auto psd = encodePsd(d);
    expect(psd.result.code == MediaIoCode::UnsupportedFeature && psd.bytes.empty(),
           "PSD export must not silently discard document slices");
    const auto restored = encoded.ok() ? decodeIisc(encoded.bytes) : IiscDecodeResult{};
    expect(encoded.ok() && restored.ok() && restored.document.relations.slices == relations.slices,
           "a slice survives native document round trip");
    SerializationLimits none;
    none.maximumLayerSlices = 0;
    expect(!encodeIisc(d, none).ok() && encoded.ok() && !decodeIisc(encoded.bytes, none).ok(),
           "the slice count limit is applied to both encoding and decoding");
    auto old = d;
    old.formatVersion.minor = 31;
    expect(!encodeIisc(old).ok(), "older formats must not silently discard a slice");
    old.relations.slices.clear();
    const auto legacy = encodeIisc(old);
    expect(legacy.ok() && decodeIisc(legacy.bytes).ok(), "a pre-slice document remains readable");

    auto invalid = relations;
    invalid.slices.push_back({"slice", "layer"});
    expect(!history.setSelectionLayerRelations(invalid).ok(), "duplicate IDs and targets are rejected");
    invalid = relations;
    invalid.slices.push_back({"other-slice", "layer"});
    expect(!history.setSelectionLayerRelations(invalid).ok(), "duplicate layer targets are rejected");
    auto other = d;
    other.layers.emplace_back(StaticBitmapLayer{{"second", "Second"}, StaticSource{"pixels"}});
    invalid = relations;
    invalid.slices.push_back({"slice", "second"});
    expect(!invalid.validate(other).empty(), "duplicate slice IDs are rejected independently of their targets");
    invalid = relations;
    invalid.slices.front().layerId = "missing";
    expect(!history.setSelectionLayerRelations(invalid).ok(), "missing layer references are rejected");
    invalid = relations;
    invalid.slices.front().id.clear();
    expect(!history.setSelectionLayerRelations(invalid).ok() && d.relations == relations,
           "invalid slice identity leaves the document unchanged");

    auto renamed = d;
    layerProperties(renamed.layers.front()).id = "renamed";
    renamed.relations.renameLayer("layer", "renamed");
    expect(renamed.relations.validate(renamed).empty() && renamed.relations.slices.size() == 1 &&
           renamed.relations.slices.front().layerId == "renamed",
           "renaming a layer identity retargets its slice");
    auto aliased = d;
    const std::string_view borrowedId = aliased.relations.slices.front().layerId;
    aliased.relations.renameLayer(borrowedId, "other");
    layerProperties(aliased.layers.front()).id = "other";
    expect(aliased.relations.slices.size() == 1 && aliased.relations.slices.front().layerId == "other" &&
           aliased.relations.validate(aliased).empty(),
           "renaming also preserves a slice when the input ID borrows its own storage");
    expect(history.removeLayer("layer").changed && d.relations.slices.empty(),
           "deleting a layer also removes its slice");
    expect(history.undo().changed && d.relations.slices == relations.slices && d.layers.size() == 1,
           "undo restores the layer and its slice atomically");
    auto cleared = d.relations;
    cleared.slices.clear();
    expect(history.setSelectionLayerRelations(cleared).changed && d.layers.size() == 1 &&
           renderFrame(d, 0).pixels.pixels == originalPixels,
           "clearing a slice preserves its layer and pixels");
    expect(history.undo().changed && d.relations.slices == relations.slices,
           "undo restores a cleared slice");
}

// The file and its scratch directory are owned exclusively by this test.
void fileAndEditRoundTrip()
{
    auto before = sample();
    auto after = before;
    after.relations.slices.push_back({"slice", "layer"});
    const auto edit = encodeIiscEdit(before, after);
    auto applied = before;
    expect(edit.ok() && applyIiscEdit(applied, edit.bytes).code == IiscErrorCode::None &&
           applied.relations == after.relations, "journal edits preserve slices");
    const auto root = std::filesystem::path(IISHAREDCANVAS_TEST_OUTPUT_DIR) / "layer-based-slice";
    std::filesystem::create_directories(root);
    const auto timeline = root / "timeline";
    std::filesystem::remove_all(timeline);
    const auto interchange = exportTimelineInterchange(after, timeline.string());
    expect(interchange.ok() && std::ranges::any_of(interchange.warnings, [](const auto &warning) {
               return warning.find("slice") != std::string::npos && warning.find("source.iisc") != std::string::npos;
           }) && std::filesystem::is_regular_file(timeline / "source.iisc"),
           "timeline exchange reports that slices remain in the native source snapshot");
    const auto path = root / "slice.iisc";
    std::filesystem::remove(path);
    DocumentFile file;
    expect(file.create(path.string(), before).ok(), "create a test working file");
    if (!file.isOpen()) return;
    DocumentHistory history(file);
    expect(history.setSelectionLayerRelations(after.relations).changed && history.undo().changed && history.redo().changed,
           "file-backed slice edits support undo and redo");
    file.close();
    expect(file.open(path.string()).ok() && file.document()->relations == after.relations,
           "file-backed slices survive reopening");
    file.close();
    // The provider may leave a synchronization lock beside its owned file.
    // This directory belongs only to this fixture and has no live handles.
    std::filesystem::remove_all(root);
}
}

int main()
{
    memoryAndFormat();
    fileAndEditRoundTrip();
    return failures ? 1 : 0;
}
