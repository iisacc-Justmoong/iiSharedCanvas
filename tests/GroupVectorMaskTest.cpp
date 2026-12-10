#include <iiSharedCanvas>
#include <Render/FrameComposite.h>
#include <iostream>
#include <stdexcept>
using namespace iiSharedCanvas;
namespace {
void require(bool value,const char* message) {if (!value) throw std::runtime_error(message);}
}
int main() try {
    Document d;d.extent={4,2};
    d.assets.emplace_back(RasterAsset{"red",makeRasterLayer(4,2,0xffff0000U)});
    VectorPath path;path.fill=SolidPaint{0xffffffffU};
    path.commands={MoveTo{{0,0}},LineTo{{2,0}},LineTo{{2,2}},LineTo{{0,2}},ClosePath{}};
    d.assets.emplace_back(VectorAsset{"mask",{4,2},{path}});
    d.layers.emplace_back(StaticBitmapLayer{{"child","Child"},StaticSource{"red"}});
    require(d.relations.groups.insert({"group","Group","",LayerGroupMode::PassThrough,true}) &&
            d.relations.groups.assign("child","group"),"prepare group");
    const auto before=d;LayerMask mask;mask.assetId="mask";mask.linkedToLayer=false;mask.channel=MaskChannel::Alpha;
    auto relations=d.relations;require(relations.groups.setVectorMask("group",mask),"set vector mask");
    DocumentHistory history(d);require(history.setSelectionLayerRelations(relations).changed,"publish vector mask");
    auto frame=renderFrame(d,0);require(frame.ok() && frame.pixels.pixels[0]==0xffff0000U &&
        frame.pixels.pixels[3]==0,"group vector compositor");
    auto batch=renderFrameLayers(d,0,{{{{0,0},{4,2}},{4,2},RasterSampling::Nearest}});
    const std::string_view ids[]{"child"};auto selected=SelectedFrameComposite{}(batch,ids);
    require(selected.ok() && selected.tiles.size()==1 && selected.tiles[0].pixels.pixels==frame.pixels.pixels,
        "detached selected-layer composition lost group vector mask");
    auto saved=encodeIisc(d);auto restored=saved.ok() ? decodeIisc(saved.bytes) : IiscDecodeResult{};
    require(restored.ok() && restored.document.relations==d.relations &&
        renderFrame(restored.document,0).pixels.pixels==frame.pixels.pixels,"group vector persistence");
    auto old=d;old.formatVersion.minor=46;require(!encodeIisc(old).ok(),"older format dropped vector mask");
    auto edit=encodeIiscEdit(before,d);auto changed=before;
    require(edit.ok() && applyIiscEdit(changed,edit.bytes).code==IiscErrorCode::None && changed.relations==d.relations,
        "incremental relationship edit lost vector mask");
    require(!assetReferences(d,"mask").empty(),"group vector reference was not retained");
    require(history.undo().changed && !d.relations.groups.find("group")->vectorMask &&
        history.redo().changed && d.relations.groups.find("group")->vectorMask,"group vector undo/redo");
    auto cov=TiledMask::fromRaster({{0,0},{4,2}},{0,0},RasterMask{{4,2},{128,128,128,128,128,128,128,128}});
    require(cov.ok(),"prepare group raster mask");auto both=d.relations;
    require(both.groups.setMask("group",LayerGroupMask{std::make_shared<const TiledMask>(std::move(cov.mask))}) &&
        history.setSelectionLayerRelations(both).changed,"add raster mask");
    auto combined=renderFrame(d,0);
    require(combined.ok() && ((combined.pixels.pixels[0]>>24)>=127 && (combined.pixels.pixels[0]>>24)<=128) &&
        (combined.pixels.pixels[3]>>24)==0,"group raster and vector masks do not multiply");
    std::cout<<"GROUP_VECTOR_MASK_OK\n";return 0;
} catch(const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
