#include <iiSharedCanvas>
#include <Document/LayerLayout.h>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

using namespace iiSharedCanvas;
namespace {
void require(bool value,const char* message) {if (!value) throw std::runtime_error(message);}
Document fixture() {
    Document document;document.extent={4,4};
    document.assets.emplace_back(RasterAsset{"pixels",makeRasterLayer(1,1,0xffffffff)});
    for (const auto* id:{"a","b","c","d","e"})
        document.layers.emplace_back(StaticBitmapLayer{{id,id},StaticSource{"pixels"}});
    return document;
}
std::vector<std::string> order(const Document& document) {
    std::vector<std::string> result;for (const auto& layer:document.layers) result.push_back(layerProperties(layer).id);
    return result;
}
}
int main() try {
    auto document=fixture();
    const auto plan=LayerArrangementPlanner{}(document,std::vector<std::string>{"b","d"},LayerArrangement::Reverse);
    require(plan.ok() && plan.order==std::vector<std::string>({"a","d","c","b","e"}) &&
            order(document)==std::vector<std::string>({"a","b","c","d","e"}),
            "Reverse did not exchange selected slots without mutating its source");
    const auto odd=LayerArrangementPlanner{}(document,std::vector<std::string>{"a","c","e"},LayerArrangement::Reverse);
    require(odd.ok() && odd.order==std::vector<std::string>({"e","b","c","d","a"}),
            "Reverse did not retain the middle selected row");
    DocumentHistory history(document);require(history.applyLayerArrangement(plan).changed && order(document)==plan.order &&
            history.undo().changed && order(document)==std::vector<std::string>({"a","b","c","d","e"}) &&
            history.redo().changed && order(document)==plan.order,"Reverse was not one reversible history edit");

    auto grouped=fixture();
    require(grouped.relations.groups.insert({"g","Group","",LayerGroupMode::PassThrough,true}) &&
            grouped.relations.groups.assign("b","g") && grouped.relations.groups.assign("c","g") &&
            grouped.relations.groups.insert({"x","Empty X","",LayerGroupMode::PassThrough,true}) &&
            grouped.relations.groups.insert({"y","Empty Y","",LayerGroupMode::PassThrough,true}) &&
            grouped.relations.groups.setEmptyGroupAnchor("x","g") && grouped.relations.groups.setEmptyGroupAnchor("y","x"),
            "Cannot prepare nested and empty group rows");
    const auto initial=std::vector<std::string>{"a","g","x","y","d","e"};
    const auto reversed=std::vector<std::string>{"a","d","x","y","g","e"};
    require(layerGroupChildren(grouped,{})==initial,"Unexpected initial group row order");
    auto group_plan=LayerArrangementPlanner{}(grouped,std::vector<std::string>{"g","d"},LayerArrangement::Reverse);
    require(group_plan.ok() && group_plan.relations.has_value(),"Reverse did not preserve empty group anchors");
    DocumentHistory group_history(grouped);
    require(group_history.applyLayerArrangement(std::move(group_plan)).changed && layerGroupChildren(grouped,{})==reversed &&
            layerGroupChildren(grouped,"g")==std::vector<std::string>({"b","c"}) &&
            group_history.undo().changed && layerGroupChildren(grouped,{})==initial &&
            group_history.redo().changed && layerGroupChildren(grouped,{})==reversed,
            "Reverse split a group or failed to restore empty group ordering");
    const auto encoded=encodeIisc(grouped);const auto restored=encoded.ok() ? decodeIisc(encoded.bytes) : IiscDecodeResult{};
    require(restored.ok() && layerGroupChildren(restored.document,{})==reversed,"Reversed group anchors were not persisted");

    auto scoped=fixture();require(scoped.relations.groups.insert({"g","Group","",LayerGroupMode::PassThrough,true}) &&
        scoped.relations.groups.assign("b","g") && scoped.relations.groups.assign("c","g"),"Cannot prepare scopes");
    const auto separate=LayerArrangementPlanner{}(scoped,std::vector<std::string>{"a","e","b","c"},LayerArrangement::Reverse);
    require(separate.ok() && separate.order==std::vector<std::string>({"e","c","b","d","a"}),
            "Reverse did not operate independently in each parent scope");
    auto locked=fixture();require(locked.relations.locks.setLayer("b",LayerLock::Structure),"Cannot prepare a lock");
    require(!LayerArrangementPlanner{}(locked,std::vector<std::string>{"b","d"},LayerArrangement::Reverse).ok(),
            "Reverse ignored a structural lock");
    auto clipped=fixture();layerProperties(clipped.layers[1]).appearance.clippedToBelow=true;
    require(!LayerArrangementPlanner{}(clipped,std::vector<std::string>{"a","d"},LayerArrangement::Reverse).ok(),
            "Reverse changed the base of a clipping relationship");
    return 0;
} catch (const std::exception& error) {std::cerr<<error.what()<<'\n';return 1;}
