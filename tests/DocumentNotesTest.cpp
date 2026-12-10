#include <iiSharedCanvasNative.h>
#include <iiFileProviderNative.h>

#include <cmath>
#include <filesystem>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>

using namespace iiSharedCanvas;
namespace {
void require(bool value,const char *message) {if (!value) throw std::runtime_error(message);}

Document fixture() {
    Document document;document.extent={10,8};
    document.assets.emplace_back(RasterAsset{"pixels",makeRasterLayer(10,8,0xff213243U)});
    document.layers.emplace_back(StaticBitmapLayer{{"layer","Layer"},StaticSource{"pixels"}});
    return document;
}
std::string pathText(const std::filesystem::path &path) {
    const auto value=path.u8string();return {value.begin(),value.end()};
}
void check() {
    auto document=fixture();
    DocumentEditor editor(document);
    const DocumentNote note{"note-1","검토 내용","Reviewer",4,5,0xff2288ccU};
    require(editor.setDocumentNotes({note}).changed,"Cannot add a document note");
    const auto initialRevision=editor.revision();
    require(!editor.setDocumentNotes({note,note}).ok() && document.notes==std::vector<DocumentNote>{note} &&
            editor.revision()==initialRevision,"Duplicate note identities changed the document");
    auto invalid=note;invalid.x=std::numeric_limits<double>::infinity();
    require(!editor.setDocumentNotes({invalid}).ok() && document.notes==std::vector<DocumentNote>{note},
            "Invalid note coordinates were accepted");
    invalid=note;invalid.text=std::string("a\0b",3);
    require(!editor.setDocumentNotes({invalid}).ok(),"A note containing NUL was accepted");
    auto legacy=document;legacy.formatVersion.minor=47;
    require(!encodeIisc(legacy).ok(),"An old format silently lost authored notes");
    legacy.notes.clear();const auto legacyBytes=encodeIisc(legacy);
    require(legacyBytes.ok() && decodeIisc(legacyBytes.bytes).ok(),"Legacy note-free documents stopped round-tripping");
    const auto bytes=encodeIisc(document);require(bytes.ok(),"Cannot encode document notes");
    auto decoded=decodeIisc(bytes.bytes);require(decoded.ok() && decoded.document.notes==document.notes,
                                                "Document notes did not survive serialization");
    SerializationLimits limit;limit.maximumDocumentNotes=0;
    require(!encodeIisc(document,limit).ok() && !decodeIisc(bytes.bytes,limit).ok(),"Note count limit was ignored");
    auto plain=document;plain.notes.clear();
    const auto painted=renderFrame(document,0),without=renderFrame(plain,0);
    require(painted.ok() && without.ok() && painted.pixels.pixels==without.pixels.pixels,
            "Document notes were included in artwork pixels");
    require(!encodePsd(document).ok(),"PSD export silently discarded document notes");

    DocumentHistory history(document);
    auto changed=note;changed.text="Changed";
    require(history.setDocumentNotes({changed}).changed && history.undo().changed && document.notes[0]==note &&
            history.redo().changed && document.notes[0]==changed,"Note history did not preserve undo and redo");
    const auto crop=CanvasCropTransaction{}(document,{{2,3},{4,3}});
    require(crop.ok() && history.applyCanvasGeometry(crop.plan).changed && document.notes[0].x==2 &&
            document.notes[0].y==2 && history.undo().changed && document.notes[0].x==4 && document.notes[0].y==5,
            "Canvas geometry failed to translate or restore the note");
    const auto rotate=ImageRotationPlan{}(document,90);
    require(rotate.ok(),"Cannot create the rotation fixture");
    const auto &t=rotate.plan.transform;
    const double expectedX=t.m11*4+t.m21*5+t.translationX,expectedY=t.m12*4+t.m22*5+t.translationY;
    require(history.applyCanvasAffine(rotate.plan).changed && document.notes[0].x==expectedX &&
            document.notes[0].y==expectedY && history.undo().changed && document.notes[0].x==4 && document.notes[0].y==5,
            "Canvas rotation failed to transform or restore the note");
    auto reframed=document;DocumentEditor direct(reframed);
    require(direct.reframeCanvas({{2,3},{4,3}}).changed && reframed.notes[0].x==2 && reframed.notes[0].y==2,
            "Direct canvas reframe did not move the note");

    iiFileProvider::native::TemporaryDirectory temporary{std::filesystem::path{IISHAREDCANVAS_TEST_OUTPUT_DIR}};
    require(temporary.isValid(),"Cannot allocate the note working-file fixture");
    const auto path=pathText(temporary.path()/"notes.iiscwork");
    DocumentFile file;require(file.create(path,plain).ok(),"Cannot create a note working file");
    DocumentHistory durable(file);
    require(durable.setDocumentNotes({note}).changed && durable.undo().changed && durable.redo().changed,
            "Durable note edit or history failed");
    file.close();DocumentFile reopened;require(reopened.open(path).ok() && reopened.document()->notes==std::vector<DocumentNote>{note},
                                             "Reopened working file lost its note");
}
} // namespace
int main() try {check();std::cout<<"DOCUMENT_NOTES_OK\n";return 0;}
catch (const std::exception &error) {std::cerr<<error.what()<<'\n';return 1;}
