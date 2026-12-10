#include <iiSharedCanvas>
#include <iiFileProviderNative.h>
#include <Document/DocumentHistory.h>
#include <File/DocumentFile.h>
#include <Layered/LayeredDocumentCodec.h>
#include <Serialization/IiscCodec.h>
#include <Validation/Validation.h>
#include <algorithm>
#include <filesystem>
#include <iostream>
#include <stdexcept>

using namespace iiSharedCanvas;
namespace {
void require(bool value,const char* message) {if(!value)throw std::runtime_error(message);}
Document fixture() {
    Document d;d.extent={4,4};d.formatVersion.minor=49;
    d.assets.emplace_back(RasterAsset{"base",makeRasterLayer(4,4,0xffffffff)});
    d.layers.emplace_back(StaticBitmapLayer{{"base-layer","Base"},StaticSource{"base"}});
    return d;
}
}
int main() try {
    const auto original=fixture();auto document=original;DocumentEditor editor(document);
    const TextRasterSource source{"한글 text","Pretendard",18.5,0xff123456};
    const auto preview=makeRasterLayer(3,2,0x80123456);
    require(editor.insertTextRasterAsset("type",preview,source).changed && document.formatVersion.minor==50,
            "Text insertion failed to upgrade the format");
    require(editor.insertLayer(StaticBitmapLayer{{"type-layer","Type"},StaticSource{"type"}}).changed,
            "Cannot attach text source to a layer");
    require(!editor.replaceRasterPixels("type",makeRasterLayer(3,2,0xff000000)).ok(),
            "A pixel edit changed a retained text preview");
    const auto upgrade=encodeIiscEdit(original,document);IiscEditImpact impact;
    require(upgrade.ok() && describeIiscEdit(upgrade.bytes,impact).code==IiscErrorCode::None &&
            std::find(impact.assets.begin(),impact.assets.end(),"base")!=impact.assets.end(),
            "Format upgrade failed to rewrite an existing raster record");
    const std::filesystem::path parent(IISHAREDCANVAS_TEST_OUTPUT_DIR);
    std::filesystem::create_directories(parent);
    iiFileProvider::native::TemporaryDirectory temporary{parent};
    const auto path=temporary.path()/"text-upgrade.iisc";
    DocumentFile file;
    require(file.create(path.string(),original).ok() && file.publishEdit(document,file.revision()).ok(),
            "Cannot persist a text format upgrade");
    file.close();Document reopened;
    require(DocumentFile::readSnapshot(path.string(),reopened).ok() &&
            findRasterAsset(reopened,"base") && findRasterAsset(reopened,"type") &&
            findRasterAsset(reopened,"type")->textSource && *findRasterAsset(reopened,"type")->textSource==source,
            "A persisted text format upgrade could not be reopened");
    const auto encoded=encodeIisc(document);
    const auto decoded=encoded.ok() ? decodeIisc(encoded.bytes) : IiscDecodeResult{};
    const auto* restored=decoded.ok() ? findRasterAsset(decoded.document,"type") : nullptr;
    require(restored && restored->textSource && *restored->textSource==source && restored->pixels.pixels==preview.pixels,
            "Text source or preview was lost during file round trip");
    const auto psd=encodePsd(document);
    require(psd.result.code==MediaIoCode::UnsupportedFeature && psd.bytes.empty(),
            "PSD export silently discarded editable text metadata");

    auto altered=document;
    findRasterAsset(altered,"type")->textSource=std::make_shared<const TextRasterSource>(
        TextRasterSource{"changed","Pretendard",20,0xff00ff00});
    const auto edit=encodeIiscEdit(document,altered);
    auto replay=document;
    require(edit.ok() && applyIiscEdit(replay,edit.bytes).code==IiscErrorCode::None &&
            findRasterAsset(replay,"type")->textSource->text=="changed",
            "Incremental edits did not include changed text metadata");

    auto historical=fixture();DocumentHistory history(historical);
    RasterAsset asset{"type",preview};asset.textSource=std::make_shared<const TextRasterSource>(source);
    require(history.insertLayerWithAsset(std::move(asset),StaticBitmapLayer{{"type-layer","Type"},StaticSource{"type"}}).changed &&
            history.undo().changed && !findAsset(historical,"type") && history.redo().changed &&
            findRasterAsset(historical,"type")->textSource && *findRasterAsset(historical,"type")->textSource==source,
            "Text asset and metadata did not survive undo and redo");
    auto invalid=historical;
    findRasterAsset(invalid,"type")->textSource=std::make_shared<const TextRasterSource>(TextRasterSource{"bad","",12,0});
    require(!validate(invalid).ok(),"A text source without a font was accepted");
    return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
