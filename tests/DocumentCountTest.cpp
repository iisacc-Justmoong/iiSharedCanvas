#include <iiSharedCanvasNative.h>
#include <iiFileProviderNative.h>

#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace iiSharedCanvas;
namespace {
void require(bool value,const char *message) {if (!value) throw std::runtime_error(message);}
Document fixture() {
    Document d;d.extent={10,8};
    d.assets.emplace_back(RasterAsset{"pixels",makeRasterLayer(10,8,0xff213243U)});
    d.layers.emplace_back(StaticBitmapLayer{{"layer","Layer"},StaticSource{"pixels"}});
    return d;
}
std::string pathText(const std::filesystem::path &path) {
    const auto value=path.u8string();return {value.begin(),value.end()};
}
void check() {
    auto document=fixture();DocumentEditor editor(document);
    DocumentCountGroup group{"g1","Cells",0xff336699U,4,12,true,{{"m1",4,5},{"m2",1,2}}};
    require(editor.setDocumentCountGroups({group}).changed,"Cannot add count groups");
    const auto revision=editor.revision();
    auto invalid=group;invalid.markers[1].id="m1";
    require(!editor.setDocumentCountGroups({invalid}).ok() && document.countGroups==std::vector<DocumentCountGroup>{group} &&
            editor.revision()==revision,"Duplicate marker identities changed the document");
    invalid=group;invalid.markers[0].x=std::numeric_limits<double>::infinity();
    require(!editor.setDocumentCountGroups({invalid}).ok(),"Infinite count position accepted");
    invalid=group;invalid.markerSize=0;
    require(!editor.setDocumentCountGroups({invalid}).ok(),"Invalid count presentation accepted");
    auto legacy=document;legacy.formatVersion.minor=48;
    require(!encodeIisc(legacy).ok(),"Legacy format silently discarded counts");
    legacy.countGroups.clear();const auto oldBytes=encodeIisc(legacy);
    require(oldBytes.ok() && decodeIisc(oldBytes.bytes).ok(),"Legacy count-free document failed to load");
    const auto bytes=encodeIisc(document);require(bytes.ok(),"Cannot encode count groups");
    const auto decoded=decodeIisc(bytes.bytes);
    require(decoded.ok() && decoded.document.countGroups==document.countGroups,"Count groups did not round-trip");
    SerializationLimits limits;limits.maximumDocumentCountMarkers=1;
    require(!encodeIisc(document,limits).ok() && !decodeIisc(bytes.bytes,limits).ok(),"Marker budget was ignored");
    auto plain=document;plain.countGroups.clear();
    const auto painted=renderFrame(document,0),without=renderFrame(plain,0);
    require(painted.ok() && without.ok() && painted.pixels.pixels==without.pixels.pixels,"Counts entered artwork pixels");
    require(!encodePsd(document).ok(),"PSD export silently discarded counts");
    DocumentHistory history(document);auto changed=group;changed.name="Reviewed";
    require(history.setDocumentCountGroups({changed}).changed && history.undo().changed && document.countGroups[0]==group &&
            history.redo().changed && document.countGroups[0]==changed,"Count undo/redo failed");
    const auto crop=CanvasCropTransaction{}(document,{{2,3},{4,3}});
    require(crop.ok() && history.applyCanvasGeometry(crop.plan).changed && document.countGroups[0].markers[0].x==2 &&
            document.countGroups[0].markers[0].y==2 && history.undo().changed &&
            document.countGroups[0].markers[0].x==4 && document.countGroups[0].markers[0].y==5,"Crop lost count positions");
    const auto rotation=ImageRotationPlan{}(document,90);require(rotation.ok(),"Cannot plan rotation");
    const auto &t=rotation.plan.transform;
    const auto x=t.m11*4+t.m21*5+t.translationX,y=t.m12*4+t.m22*5+t.translationY;
    require(history.applyCanvasAffine(rotation.plan).changed && document.countGroups[0].markers[0].x==x &&
            document.countGroups[0].markers[0].y==y && history.undo().changed &&
            document.countGroups[0].markers[0].x==4 && document.countGroups[0].markers[0].y==5,"Rotation lost count positions");
    auto reframed=document;DocumentEditor direct(reframed);
    require(direct.reframeCanvas({{2,3},{4,3}}).changed && reframed.countGroups[0].markers[0].x==2 &&
            reframed.countGroups[0].markers[0].y==2,"Direct reframe lost count positions");
    iiFileProvider::native::TemporaryDirectory temporary{std::filesystem::path{IISHAREDCANVAS_TEST_OUTPUT_DIR}};
    require(temporary.isValid(),"Cannot allocate count fixture");
    const auto path=pathText(temporary.path()/"counts.iiscwork");DocumentFile file;
    require(file.create(path,plain).ok(),"Cannot create count working file");
    DocumentHistory durable(file);
    require(durable.setDocumentCountGroups({group}).changed && durable.undo().changed && durable.redo().changed,
            "Durable count edit failed");
    file.close();DocumentFile reopened;
    require(reopened.open(path).ok() && reopened.document()->countGroups==std::vector<DocumentCountGroup>{group},
            "Working file lost count groups");
}
}
int main() try {check();std::cout<<"DOCUMENT_COUNT_OK\n";return 0;}
catch (const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
