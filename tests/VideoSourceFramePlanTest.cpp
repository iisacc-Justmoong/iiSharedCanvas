#include <Document/VideoSourceFramePlan.h>
#include <iiSharedCanvas.h>
#include <array>
#include <cstdint>
#include <iostream>
#include <optional>
#include <vector>
#ifdef IISHAREDCANVAS_NATIVE_API
#include <Document/DocumentHistory.h>
#include <iiFileProviderNative.h>
#include <filesystem>
#endif

using namespace iiSharedCanvas;
namespace {
// The source runs at half the document rate. A hidden observer shares the
// original video asset, so edits may not destroy or replace its owned frames.
Document fixture() {
    Document doc;doc.extent={1,1};doc.timeline={{48,1},8};doc.formatVersion.minor=30;
    doc.assets.emplace_back(RasterAsset{"back",makeRasterLayer(1,1,0xff000000U)});
    doc.assets.emplace_back(VideoAsset{"movie",{24,1},{makeRasterLayer(1,1,0xffff0000U),
        makeRasterLayer(1,1,0xff00ff00U),makeRasterLayer(1,1,0xff0000ffU)}});
    doc.layers.emplace_back(StaticBitmapLayer{{"back-layer","Background"},StaticSource{"back"}});
    VideoLayer observer{{"observer","Observer"},StaticSource{"movie"}};observer.properties.visible=false;
    doc.layers.emplace_back(observer);
    VideoLayer video{{"video","Video"},StaticSource{"movie"}};video.properties.frameRange=LayerFrameRange{2,7};
    doc.layers.emplace_back(video);return doc;
}
std::optional<FrameIndex> sample(const Document& document,FrameIndex frame) {
    const auto* layer=findVideoLayer(document,"video");return layer ? videoFrameIndexAt(document,*layer,frame) : std::nullopt;
}
#ifdef IISHAREDCANVAS_NATIVE_API
// Exercise durable publication in an isolated resource-backed test directory.
// The temporary owner removes only its own files after all bindings close.
template<class Expect> void fileHistory(Expect &&expect) {
    const std::filesystem::path parent(IISHAREDCANVAS_TEST_OUTPUT_DIR);
    std::filesystem::create_directories(parent);
    iiFileProvider::native::TemporaryDirectory temporary(parent);
    expect(temporary.isValid(),"File history test requires an isolated directory");
    if (!temporary.isValid()) return;
    const auto path=(temporary.path()/"video-history.iisc").string();
    DocumentFile file;
    if (!file.create(path,fixture()).ok()) { expect(false,"Cannot create the video working file");return; }
    DocumentHistory history(file);VideoSourceFramePlanner planner;
    auto planned=planner.execute(*file.document(),"video",VideoSourceFrameOperation::insertBlank,3,32);
    expect(planned.ok() && history.applyVideoSourceFrames(planned.plan).changed,
           "File history must commit the complete source-frame edit");
    Document snapshot;
    expect(DocumentFile::readSnapshot(path,snapshot).ok() && !sample(snapshot,3) && sample(snapshot,8)==2,
           "A reopened working file must contain edited frame timing");
    expect(history.undo().changed && DocumentFile::readSnapshot(path,snapshot).ok() &&
           sample(snapshot,3)==0 && snapshot.timeline.frameCount==8,
           "File undo must atomically restore the source timing");
    expect(history.redo().changed && DocumentFile::readSnapshot(path,snapshot).ok() &&
           !sample(snapshot,3) && snapshot.timeline.frameCount==9,
           "File redo must atomically restore the edited timing");
    DocumentFile stale;
    if (!stale.open(path).ok()) { expect(false,"Cannot open a second working-file binding");return; }
    DocumentHistory staleHistory(stale);
    const auto stalePlan=planner.execute(*stale.document(),"video",VideoSourceFrameOperation::duplicate,4,32);
    expect(stalePlan.ok() && history.undo().changed &&
           staleHistory.applyVideoSourceFrames(stalePlan.plan).code==DocumentHistoryCode::Conflict,
           "A stale file binding must not publish a plan over a newer revision");
    expect(DocumentFile::readSnapshot(path,snapshot).ok() && sample(snapshot,3)==0 &&
           snapshot.timeline.frameCount==8,"A stale publication must not alter the durable document");
}
#endif
}
int main() {
    int failures=0;
    const auto expect=[&](bool value,const char* message) {
        if (!value) { std::cerr<<message<<'\n';++failures; }
    };
    auto source=fixture();expect(validate(source).ok(),"Fixture is invalid");
    const auto original=encodeIisc(source);expect(original.ok(),"Cannot encode existing video format");
    const auto legacy=decodeIisc(original.bytes);
    expect(legacy.ok() && legacy.document.formatVersion.minor==30 && sample(legacy.document,4)==1,
           "An unedited older document must remain readable");
    VideoSourceFramePlanner planner;
    const auto inserted=planner.execute(source,"video",VideoSourceFrameOperation::insertBlank,3,32);
    expect(inserted.ok(),"A valid source-frame insertion was rejected");
    if (!inserted.ok()) return 1;
    expect(inserted.plan.range==LayerFrameRange{2,8} && inserted.plan.timelineFrameCount==9,
           "Insertion must extend only the necessary layer and document ranges");
    const std::vector<std::optional<FrameIndex>> insertedFrames{0,std::nullopt,0,1,1,2,2};
    expect(inserted.plan.frames==insertedFrames,"Insertion did not preserve rationally sampled frames");
    expect(encodeIisc(source).bytes==original.bytes,"Planning changed its borrowed document");
    auto edited=source;edited.formatVersion.minor=CurrentFormatMinor;
    edited.timeline.frameCount=inserted.plan.timelineFrameCount;
    auto* layer=findVideoLayer(edited,"video");layer->properties.frameRange=inserted.plan.range;
    layer->playback.frameMap=inserted.plan.frames;
    expect(validate(edited).ok(),"The explicit source-frame mapping must validate");
    expect(sample(edited,2)==0 && !sample(edited,3) && sample(edited,4)==0 && sample(edited,8)==2,
           "Sampling ignored the explicit source-frame mapping");
    expect(renderFrame(edited,3).pixels.pixels[0]==0xff000000U &&
           renderFrame(edited,4).pixels.pixels[0]==0xffff0000U,
           "A transparent frame must reveal the original background");
    const auto encoded=encodeIisc(edited);const auto decoded=decodeIisc(encoded.bytes);
    expect(encoded.ok() && decoded.ok() && sample(decoded.document,8)==2 && !sample(decoded.document,3),
           "Explicit source-frame mappings must survive the binary round trip");
    if (!encoded.ok() || !decoded.ok()) return 1;
    expect(findVideoAsset(decoded.document,"movie")->frames[1].pixels[0]==0xff00ff00U &&
           std::get<StaticSource>(findVideoLayer(decoded.document,"observer")->source).assetId=="movie",
           "Shared original video content must remain intact");
    const auto duplicated=planner.execute(source,"video",VideoSourceFrameOperation::duplicate,4,32);
    expect(duplicated.ok() && duplicated.plan.frames==std::vector<std::optional<FrameIndex>>{0,0,1,1,1,2,2},
           "Duplicating a source frame must preserve all later frames");
    const auto removed=planner.execute(source,"video",VideoSourceFrameOperation::remove,4,32);
    expect(removed.ok() && removed.plan.frames==std::vector<std::optional<FrameIndex>>{0,0,1,2,2} &&
           removed.plan.timelineFrameCount==8,"Deleting a frame must not shorten the shared document timeline");
    expect(!planner.execute(source,"video",VideoSourceFrameOperation::duplicate,1,32).ok(),
           "An out-of-exposure edit must fail");
    expect(!planner.execute(source,"video",VideoSourceFrameOperation::duplicate,4,2).ok(),
           "The mapping budget must be enforced before allocating");
    auto invalid=edited;findVideoLayer(invalid,"video")->playback.frameMap.pop_back();
    expect(!validate(invalid).ok(),"A mismatched mapping length must fail validation");
    invalid=edited;findVideoLayer(invalid,"video")->playback.frameMap[0]=99;
    expect(!validate(invalid).ok(),"An out-of-range source frame must fail validation");
    invalid=edited;invalid.formatVersion.minor=30;
    expect(!validate(invalid).ok(),"A mapping cannot be written under the older format version");
    SerializationLimits limits;limits.maximumTotalVideoFrameMappings=6;
    expect(!encodeIisc(edited,limits).ok() && !decodeIisc(encoded.bytes,limits).ok(),
           "Both writer and reader must enforce the frame-mapping budget");
    auto truncated=encoded.bytes;truncated.pop_back();
    expect(!decodeIisc(truncated).ok(),"Truncated mapping data must be rejected");
    const auto edit=encodeIiscEdit(source,edited);auto replay=source;
    expect(edit.ok() && applyIiscEdit(replay,edit.bytes).code==IiscErrorCode::None &&
           sample(replay,8)==2 && !sample(replay,3),
           "Incremental journal replay must retain the changed mapping");
#ifdef IISHAREDCANVAS_NATIVE_API
    auto retained=source;DocumentHistory history(retained);
    expect(history.applyVideoSourceFrames(inserted.plan).changed && !sample(retained,3) &&
           retained.timeline.frameCount==9,"The complete edit must be one history transaction");
    expect(history.undo().changed && retained.timeline.frameCount==8 && sample(retained,3)==0 &&
           findVideoLayer(retained,"video")->playback.frameMap.empty(),
           "Undo must restore the original source timing and document length");
    expect(history.redo().changed && !sample(retained,3) && retained.timeline.frameCount==9,
           "Redo must restore the complete edited timing");
    auto stale=fixture();DocumentHistory staleHistory(stale);
    expect(staleHistory.setLayerName("video","Changed").changed &&
           staleHistory.applyVideoSourceFrames(inserted.plan).code==DocumentHistoryCode::Conflict,
           "A plan based on an older document revision must not be committed");
    auto budgeted=fixture();DocumentHistoryLimits tiny;tiny.maximumBytes=1;
    DocumentHistory limited(budgeted,tiny);
    expect(limited.applyVideoSourceFrames(inserted.plan).code==DocumentHistoryCode::BudgetExceeded &&
           budgeted.timeline.frameCount==8 && sample(budgeted,3)==0,
           "An insufficient history budget must leave timing and frames unchanged");
    auto malformed=inserted.plan;malformed.frames[0]=99;
    auto protectedDocument=fixture();DocumentHistory protectedHistory(protectedDocument);
    expect(protectedHistory.applyVideoSourceFrames(malformed).code==DocumentHistoryCode::InvalidArgument &&
           protectedDocument.timeline.frameCount==8 && sample(protectedDocument,3)==0 &&
           protectedHistory.statistics().undoEntries==0,
           "Invalid mapped indices must roll back the entire edit");
    auto changedSource=fixture();DocumentHistory sourceHistory(changedSource);
    findVideoAsset(changedSource,"movie")->frameRate={12,1};
    expect(sourceHistory.applyVideoSourceFrames(inserted.plan).code==DocumentHistoryCode::Conflict &&
           changedSource.timeline.frameCount==8,"An out-of-band source-rate change invalidates a plan");
#endif
    auto locked=fixture();locked.relations.locks.setLayer("video",LayerLock::Pixels);
    expect(!planner.execute(locked,"video",VideoSourceFrameOperation::insertBlank,3,32).ok(),
           "A locked source-video layer must reject planning");
    auto trimmed=fixture();auto* trim=findVideoLayer(trimmed,"video");
    trim->playback.sourceInFrame=1;trim->playback.sourceOutFrame=3;trim->playback.endBehavior=VideoEndBehavior::Hold;
    const auto held=planner.execute(trimmed,"video",VideoSourceFrameOperation::duplicate,6,32);
    expect(held.ok() && held.plan.frames==std::vector<std::optional<FrameIndex>>{1,1,2,2,2,2,2},
           "Planning must preserve the trimmed source and held final frame");
#ifdef IISHAREDCANVAS_NATIVE_API
    const auto second=planner.execute(retained,"video",VideoSourceFrameOperation::remove,3,32);
    expect(second.ok() && history.applyVideoSourceFrames(second.plan).changed && sample(retained,3)==0 &&
           history.undo().changed && !sample(retained,3),
           "Subsequent frame edits must use the explicit mapping and undo independently");
    fileHistory(expect);
#endif
    return failures ? 1 : 0;
}
