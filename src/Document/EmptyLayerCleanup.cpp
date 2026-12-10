#include "Document/EmptyLayerCleanup.h"
#include "Validation/Validation.h"
#include <algorithm>
#include <new>
#include <optional>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace iiSharedCanvas {
EmptyLayerCleanupResult EmptyLayerCleanup::execute(const Document& document,const EmptyLayerCleanupLimits& limits) const {
    EmptyLayerCleanupResult result;result.plan.sourceRevision=document.authorship.revision();
    if (!limits.maximumLayers || !limits.maximumGroups || !limits.maximumPixels || !limits.maximumRelationships ||
        document.layers.size()>limits.maximumLayers || document.relations.groups.groups().size()>limits.maximumGroups)
        return {{},"Empty-layer cleanup exceeds its structural budget"};
    if (!validate(document).ok()) return {{},"The document is invalid"};
    try {
        std::uint64_t work=0;
        const auto charge=[&](std::uint64_t value) {
            if (value>limits.maximumRelationships-work) return false;
            work+=value;return true;
        };
        // Index immutable IDs once. Repeated linear asset, link and keyframe
        // searches otherwise grow with the product of document collections,
        // even when every inspected raster is tiny.
        std::unordered_map<std::string_view,const Asset*> assets;
        if (!charge(document.assets.size())) return {{},"Empty-layer cleanup exceeds its relationship budget"};
        assets.reserve(document.assets.size());
        for (const auto& asset:document.assets) assets.emplace(assetId(asset),&asset);
        std::unordered_set<std::string_view> linked_layers;
        if (!charge(document.relations.links.edges().size())) return {{},"Empty-layer cleanup exceeds its relationship budget"};
        for (const auto& edge:document.relations.links.edges()) {
            linked_layers.insert(edge.first);linked_layers.insert(edge.second);
        }
        std::unordered_map<std::string_view,std::vector<std::string_view>> keyed_assets;
        for (const auto& frame:document.frames) for (const auto& key:frame.keyframes) {
            if (!charge(1)) return {{},"Empty-layer cleanup exceeds its relationship budget"};
            keyed_assets[key.layerId].push_back(key.assetId);
        }
        std::unordered_map<std::string_view,bool> cache;
        const auto empty_asset=[&](std::string_view id)->std::optional<bool> {
            if (const auto found=cache.find(id);found!=cache.end()) return found->second;
            const auto found=assets.find(id);
            if (found==assets.end()) return {};
            const auto* asset=found->second;
            bool empty=false;
            const auto pixels=[&](const ::RasterLayer& raster)->std::optional<bool> {
                if (raster.pixels.size()>limits.maximumPixels-result.plan.inspectedPixels) return {};
                result.plan.inspectedPixels+=raster.pixels.size();
                return std::ranges::none_of(raster.pixels,[](std::uint32_t pixel){return (pixel>>24)!=0;});
            };
            if (const auto* raster=std::get_if<RasterAsset>(asset)) {
                if (raster->scene3D) empty=false;
                else if (raster->nativeColor) {
                    // The display alpha is rounded to 8 bits and can be zero
                    // for a real 16-bit or float sample. Inspect the retained
                    // alpha before deciding a source may be deleted.
                    if (raster->pixels.pixels.size()>limits.maximumPixels-result.plan.inspectedPixels) return {};
                    result.plan.inspectedPixels+=raster->pixels.pixels.size();
                    if (!raster->nativeColor->alpha) empty=false;
                    else {
                        if (!document.colorEncoding) return {};
                        const auto& encoding=*document.colorEncoding;
                        const auto channels=documentColorChannels(encoding);
                        const auto width=encoding.depth==DocumentSampleDepth::U8 ? 1U :
                            encoding.depth==DocumentSampleDepth::U16 ? 2U : 4U;
                        const auto stride=std::size_t(channels+1)*width;
                        empty=true;
                        for (std::size_t i=0;i<raster->pixels.pixels.size();++i) {
                            const auto at=i*stride+std::size_t(channels)*width;
                            std::uint32_t bits=0;
                            for (unsigned j=0;j<width;++j) bits|=std::uint32_t(raster->nativeColor->samples[at+j])<<(8*j);
                            if (width==4) bits&=0x7fffffffU; // Positive and negative float zero are both transparent.
                            if (bits) {empty=false;break;}
                        }
                    }
                } else {const auto value=pixels(raster->pixels);if (!value) return {};empty=*value;}
            } else if (const auto* chunks=std::get_if<ChunkedRasterAsset>(asset)) {
                empty=true;
                for (const auto& chunk:chunks->chunks) {
                    const auto value=pixels(chunk.pixels);if (!value) return {};
                    if (!*value) {empty=false;break;}
                }
            } else if (const auto* vector=std::get_if<VectorAsset>(asset)) empty=vector->paths.empty();
            cache.emplace(id,empty);return empty;
        };
        std::unordered_set<std::string_view> removed;
        for (std::size_t i=0;i<document.layers.size();++i) {
            const auto& layer=document.layers[i];const auto& properties=layerProperties(layer);
            if (layerRole(layer)!=LayerRole::Artwork || document.relations.locks.effective(document,properties.id)!=LayerLock::None ||
                properties.appearance.clippedToBelow || (i+1<document.layers.size() &&
                layerProperties(document.layers[i+1]).appearance.clippedToBelow)) continue;
            if (linked_layers.contains(properties.id) || std::holds_alternative<VideoLayer>(layer)) continue;
            if (const auto* dynamic=std::get_if<DynamicBitmapLayer>(&layer);
                dynamic && (!dynamic->originalFrames.empty() || dynamic->sourceFootage)) continue;
            bool empty=true,found=false;
            if (const auto* source=staticLayerSource(layer)) {
                found=true;const auto value=empty_asset(source->assetId);
                if (!value) return {{},"Empty-layer cleanup cannot inspect the source within its pixel budget"};
                empty=*value;
            } else if (keyframedLayerSource(layer)) {
                if (const auto keys=keyed_assets.find(properties.id);keys!=keyed_assets.end())
                    for (const auto key:keys->second) {
                        found=true;const auto value=empty_asset(key);
                        if (!value) return {{},"Empty-layer cleanup cannot inspect the source within its pixel budget"};
                        if (!*value) {empty=false;break;}
                    }
            } else continue;
            if (found && empty) {result.plan.layers.push_back(properties.id);removed.insert(properties.id);}
        }
        // Remove groups only from leaves upward. Locked descendants count as
        // retained content, including a locked but otherwise empty group.
        std::unordered_set<std::string_view> removed_groups;
        bool progress=true;
        while (progress) {
            progress=false;
            for (const auto& group:document.relations.groups.groups()) {
                if (removed_groups.contains(group.id)) continue;
                // Even an empty folder may own a hand-authored mask. Removing
                // it would discard data that cannot be inferred from pixels.
                if (group.mask || group.vectorMask || group.appearance!=LayerGroupAppearance{}) continue;
                bool locked=false,occupied=false;
                auto ancestor=std::string_view(group.id);
                for (std::size_t depth=0;!ancestor.empty();++depth) {
                    if (depth>document.relations.groups.groups().size()) return {{},"Invalid group ancestry"};
                    for (const auto& lock:document.relations.locks.groups()) {
                        if (!charge(1)) return {{},"Empty-group cleanup exceeds its relationship budget"};
                        if (lock.id==ancestor && lock.flags!=LayerLock::None) {locked=true;break;}
                    }
                    if (locked) break;
                    const auto* current=document.relations.groups.find(ancestor);
                    if (!current) return {{},"Invalid group ancestry"};
                    ancestor=current->parentId;
                }
                if (locked) continue;
                for (const auto& member:document.relations.groups.memberships()) {
                    if (!charge(1)) return {{},"Empty-group cleanup exceeds its relationship budget"};
                    if (member.groupId==group.id && !removed.contains(member.layerId)) {occupied=true;break;}
                }
                if (occupied) continue;
                for (const auto& child:document.relations.groups.groups()) {
                    if (!charge(1)) return {{},"Empty-group cleanup exceeds its relationship budget"};
                    if (child.parentId==group.id && !removed_groups.contains(child.id)) {occupied=true;break;}
                }
                if (!occupied) {removed_groups.insert(group.id);result.plan.groups.push_back(group.id);progress=true;}
            }
        }
        return result;
    } catch (const std::bad_alloc&) {return {{},"Insufficient memory to inspect empty layers"};}
      catch (...) {return {{},"Cannot inspect empty layers"};}
}
} // namespace iiSharedCanvas
