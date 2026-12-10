#include <iiSharedCanvas>
#include <cmath>
#include <iostream>
#include <limits>
#include <memory>
#include <string_view>

using namespace iiSharedCanvas;
namespace {
int failures = 0;
void expect(bool value, std::string_view message) {
    if (!value) { ++failures; std::cerr << message << '\n'; }
}

// A group mask limits the group's composite, including pass-through blend
// modes, without mutating either input layer or the underlying backdrop.
Document sample() {
    Document document; document.extent = {2, 2};
    document.assets.emplace_back(RasterAsset{"background", makeRasterLayer(2, 2, 0xff808080)});
    document.assets.emplace_back(RasterAsset{"paint", makeRasterLayer(2, 2, 0xffff0000)});
    document.layers.emplace_back(StaticBitmapLayer{{"base", "Base"}, StaticSource{"background"}});
    document.layers.emplace_back(StaticBitmapLayer{{"top", "Top"}, StaticSource{"paint"}});
    layerProperties(document.layers.back()).blendMode = RasterBlendMode::Multiply;
    expect(document.relations.groups.insert({"group", "Group", "", LayerGroupMode::PassThrough, true}) &&
           document.relations.groups.assign("top", "group"), "prepare the group");
    return document;
}

void groupMaskRoundTrip() {
    auto document = sample();
    const auto before = document;
    const auto original = renderFrame(document, 0);
    expect(original.ok(), "render unmasked group");
    auto coverage = TiledMask::fromRaster({{0,0},{2,2}}, {0,0}, RasterMask{{2,2}, {0,64,128,255}});
    expect(coverage.ok(), "prepare bounded coverage");
    if (!coverage.ok() || !original.ok()) return;
    auto caller_wrapper = std::make_shared<TiledMask>(coverage.mask);
    LayerGroupMask mask{caller_wrapper, true, false, 1.0};
    auto relations = document.relations;
    expect(relations.groups.setMask("group", mask), "set a group mask");
    *caller_wrapper = TiledMask{};
    const auto* detached = relations.groups.find("group");
    expect(detached && detached->mask && detached->mask->coverage->coverage(1,1) == 255,
           "the group must detach a caller-owned mutable wrapper");
    mask.coverage = std::make_shared<TiledMask>(coverage.mask);
    expect(!relations.groups.setMask("missing", mask), "reject a missing group");
    auto invalid = mask; invalid.density = std::numeric_limits<double>::quiet_NaN();
    expect(!relations.groups.setMask("group", invalid), "reject a non-finite density");
    DocumentHistory history(document);
    expect(history.setSelectionLayerRelations(relations).changed, "publish group mask in one history edit");
    const auto rendered = renderFrame(document, 0);
    expect(rendered.ok() && rendered.pixels.pixels[0] == 0xff808080 &&
           rendered.pixels.pixels[3] == original.pixels.pixels[3] &&
           rendered.pixels.pixels[1] != 0xff808080 && rendered.pixels.pixels[1] != original.pixels.pixels[1],
           "pass-through masking preserves the backdrop and partial coverage");
    const auto saved = encodeIisc(document);
    const auto edit = encodeIiscEdit(before, document);
    auto changed = before;
    expect(edit.ok() && applyIiscEdit(changed,edit.bytes).code==IiscErrorCode::None &&
           changed.relations==document.relations,
           "file-backed relationship edits retain the versioned group mask");
    SerializationLimits no_tiles; no_tiles.maximumSelectionTiles=0;
    expect(!encodeIisc(document,no_tiles).ok() && (!saved.ok() || !decodeIisc(saved.bytes,no_tiles).ok()),
           "serialization enforces the aggregate sparse-mask budget");
    const auto loaded = saved.ok() ? decodeIisc(saved.bytes) : IiscDecodeResult{};
    const auto* saved_group = loaded.ok() ? loaded.document.relations.groups.find("group") : nullptr;
    expect(saved_group && saved_group->mask && saved_group->mask->coverage &&
           saved_group->mask->coverage->coverage(1,1) == 255 &&
           renderFrame(loaded.document,0).pixels.pixels == rendered.pixels.pixels,
           "group coverage and composition survive a document round trip");
    auto old = document; old.formatVersion = {CurrentFormatMajor, 29};
    expect(!encodeIisc(old).ok(), "older format must reject group masks without dropping them");
    expect(history.undo().changed && !document.relations.groups.find("group")->mask &&
           history.redo().changed && document.relations.groups.find("group")->mask,
           "undo and redo restore the group mask atomically");
    auto isolated = document.relations;
    expect(isolated.groups.setMode("group", LayerGroupMode::Isolated) &&
           history.setSelectionLayerRelations(isolated).changed, "select isolated group mode");
    const auto iso = renderFrame(document, 0);
    expect(iso.ok() && iso.pixels.pixels[0] == 0xff808080 && iso.pixels.pixels[3] == 0xffff0000,
           "isolated masking preserves the backdrop and applies full coverage");
    auto reversed = mask; reversed.inverted = true;
    auto inverted = document.relations;
    expect(inverted.groups.setMask("group", reversed) && history.setSelectionLayerRelations(inverted).changed,
           "invert the group's coverage");
    const auto inverse = renderFrame(document, 0);
    expect(inverse.ok() && inverse.pixels.pixels[0] == 0xffff0000 && inverse.pixels.pixels[3] == 0xff808080,
           "inverted coverage applies at both endpoints");
}

// An empty detected-object group must remain immediately above its source
// without inventing a drawable layer. Its stable reference is removed or
// retargeted together with edits to that source.
void emptyGroupAnchorRoundTrip() {
    auto document = sample();
    auto &tree = document.relations.groups;
    expect(tree.insert({"empty", "Object", "", LayerGroupMode::PassThrough, true}) &&
           tree.setEmptyGroupAnchor("empty", "base"), "anchor an empty group above a sibling layer");
    expect(tree.find("empty") && tree.find("empty")->emptyAboveLayerId == "base" &&
           document.relations.validate(document).empty(), "validate an anchor to a same-parent layer");
    const auto encoded = encodeIisc(document);
    const auto loaded = encoded.ok() ? decodeIisc(encoded.bytes) : IiscDecodeResult{};
    expect(loaded.ok() && loaded.document.relations.groups.find("empty") &&
           loaded.document.relations.groups.find("empty")->emptyAboveLayerId == "base",
           "persist an empty group's anchor with the document");
    auto old = document; old.formatVersion = {CurrentFormatMajor, 29};
    expect(!encodeIisc(old).ok(), "do not silently omit an anchor in an older format");
    auto missing = document;
    expect(missing.relations.groups.setEmptyGroupAnchor("empty", "missing") &&
           !missing.relations.validate(missing).empty(), "reject a reference to a missing layer on commit");
    auto different = document;
    expect(different.relations.groups.setEmptyGroupAnchor("empty", "top") &&
           !different.relations.validate(different).empty(), "reject an anchor under another parent");
    auto moved = document;
    expect(moved.relations.groups.assign("base", "group") &&
           moved.relations.groups.find("empty")->emptyAboveLayerId.empty(),
           "clear the reference when its layer changes parent");
    auto reparented = document;
    expect(reparented.relations.groups.setParent("empty", "group") &&
           reparented.relations.groups.find("empty")->emptyAboveLayerId.empty(),
           "clear the reference when the empty group changes parent");
    auto renamed = document;
    renamed.relations.renameLayer("base", "renamed");
    expect(renamed.relations.groups.find("empty")->emptyAboveLayerId == "renamed",
           "retarget the reference when its layer is renamed");
    auto removed = document;
    removed.relations.removeLayer("base");
    expect(removed.relations.groups.find("empty")->emptyAboveLayerId.empty(),
           "clear the reference when its layer is deleted");
    expect(!tree.setEmptyGroupAnchor("missing", "base"), "reject an absent group");
}

// Group transforms and links are versioned values, and their composition must
// survive codec, history, canvas geometry and independent artboard movement.
void transformedGroupMaskAndLinks() {
    auto document=sample();
    auto coverage=TiledMask::fromRaster({{0,0},{2,2}},{0,0},RasterMask{{2,2},{255,0,0,255}});
    expect(coverage.ok(),"prepare affine mask coverage");
    if (!coverage.ok()) return;
    LayerGroupMask mask{std::make_shared<TiledMask>(coverage.mask)};
    auto invalid=mask;invalid.transform.m22=0;
    expect(!document.relations.groups.setMask("group",invalid),"reject a singular group mask transform");
    expect(document.relations.groups.setMask("group",mask),"install an identity group mask");
    auto legacy=document;legacy.formatVersion.minor=44;
    auto legacyBytes=encodeIisc(legacy);
    auto legacyRead=legacyBytes.ok() ? decodeIisc(legacyBytes.bytes) : IiscDecodeResult{};
    expect(legacyRead.ok() && legacyRead.document.relations.groups.find("group")->mask->transform.m11==1,
           "read legacy group masks with identity transforms");
    mask.transform.translationX=1;
    DocumentHistory history(document);
    auto relations=document.relations;
    expect(relations.groups.setMask("group",mask) && history.setSelectionLayerRelations(relations).changed,
           "publish an affine group mask");
    const auto rendered=renderFrame(document,0);
    expect(rendered.ok() && rendered.pixels.pixels[0]==0xff808080 && rendered.pixels.pixels[1]!=0xff808080 &&
           rendered.pixels.pixels[2]==0xff808080 && rendered.pixels.pixels[3]==0xff808080,
           "group coverage follows its affine transform");
    const auto saved=encodeIisc(document);
    const auto loaded=saved.ok() ? decodeIisc(saved.bytes) : IiscDecodeResult{};
    expect(loaded.ok() && loaded.document.relations==document.relations &&
           renderFrame(loaded.document,0).pixels.pixels==rendered.pixels.pixels,
           "round trip a transformed group mask");
    auto unsupported=document;unsupported.formatVersion.minor=44;
    expect(!encodeIisc(unsupported).ok(),"older format must reject a transformed group mask");
    expect(history.undo().changed && document.relations.groups.find("group")->mask->transform.translationX==0 &&
           history.redo().changed && document.relations.groups.find("group")->mask->transform.translationX==1,
           "group mask affine edits are reversible");

    const auto beforeRotation=renderFrame(document,0);
    const auto rotation=ImageRotationPlan{}(document,90);
    expect(rotation.ok() && history.applyCanvasAffine(rotation.plan).changed,
           "rotate canvas and group mask together");
    const auto rotated=renderFrame(document,0);
    expect(rotated.ok() && beforeRotation.ok() &&
           rotated.pixels.pixels[0]==beforeRotation.pixels.pixels[2] &&
           rotated.pixels.pixels[1]==beforeRotation.pixels.pixels[0] &&
           rotated.pixels.pixels[2]==beforeRotation.pixels.pixels[3] &&
           rotated.pixels.pixels[3]==beforeRotation.pixels.pixels[1],
           "rotating a canvas preserves the group's composite");
    expect(history.undo().changed && renderFrame(document,0).pixels.pixels==beforeRotation.pixels.pixels,
           "canvas rotation restores the original group mask on undo");

    auto linked=sample();
    expect(linked.relations.groups.insert({"other","Other","",LayerGroupMode::PassThrough,true}) &&
           linked.relations.links.connect("base","group") && linked.relations.links.connect("base","other") &&
           linked.relations.validate(linked).empty(),"validate group and layer links");
    auto linkOld=linked;linkOld.formatVersion.minor=44;
    expect(!encodeIisc(linkOld).ok(),"older format must reject group link endpoints");
    const auto linkBytes=encodeIisc(linked);
    const auto linkRead=linkBytes.ok() ? decodeIisc(linkBytes.bytes) : IiscDecodeResult{};
    expect(linkRead.ok() && linkRead.document.relations.links==linked.relations.links,
           "round trip group link endpoints");
    DocumentHistory linkHistory(linked);
    expect(linkHistory.removeLayer("base").changed && linked.relations.links.connected("group","other") &&
           linkHistory.undo().changed && linked.relations.links.connected("base","group") &&
           linked.relations.links.connected("base","other"),
           "deleting an articulation layer retains surviving links and undo restores them");
    auto locked=sample();locked.relations.locks.setLayer("top",LayerLock::Structure);
    auto lockedLinks=locked.relations;lockedLinks.links.connect("group","base");
    DocumentEditor lockedEditor(locked);
    expect(!lockedEditor.setSelectionLayerRelations(std::move(lockedLinks)).ok() && locked.relations.links.edges().empty(),
           "a structurally locked descendant protects its group links");

    auto board=sample();board.extent={8,4};
    board.artboards.push_back({"board","Board",{{0,0},{2,2}},0});
    layerProperties(board.layers.back()).artboardId="board";
    expect(board.relations.groups.setMask("group",LayerGroupMask{std::make_shared<TiledMask>(coverage.mask)}),
           "install an artboard group mask");
    DocumentEditor boardEditor(board);
    expect(boardEditor.setArtboardRegion("board",{{2,1},{2,2}}).changed &&
           board.relations.groups.find("group")->mask->transform.translationX==2 &&
           board.relations.groups.find("group")->mask->transform.translationY==1,
           "artboard movement retains the document-space group mask");
}
} // namespace

int main() {
    groupMaskRoundTrip();
    emptyGroupAnchorRoundTrip();
    transformedGroupMaskAndLinks();
    if (failures) return 1;
    std::cout << "LAYER_GROUP_MASK_OK\n";
    return 0;
}
