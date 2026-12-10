#include "Document/AppearanceBake.h"
#include "Document/CanvasSampling.h"
#include "Document/LinkedAssetResolver.h"
#include "Render/FrameRenderer.h"
#include "Validation/Validation.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <new>
#include <optional>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>
#include <unordered_map>
#include <utility>

namespace iiSharedCanvas {
namespace {
// These helpers operate only on detached values. Transforms use the same
// composition order as CanvasSampling and FrameRenderer.
AffineTransform compose(const AffineTransform& a,const AffineTransform& b) {
    return {a.m11*b.m11+a.m21*b.m12,a.m12*b.m11+a.m22*b.m12,
        a.m11*b.m21+a.m21*b.m22,a.m12*b.m21+a.m22*b.m22,
        a.m11*b.translationX+a.m21*b.translationY+a.translationX,
        a.m12*b.translationX+a.m22*b.translationY+a.translationY};
}
std::optional<AffineTransform> inverse(const AffineTransform& t) {
    const auto d=t.m11*t.m22-t.m12*t.m21;
    if (!std::isfinite(d) || std::abs(d)<=1e-12) return {};
    AffineTransform value{t.m22/d,-t.m12/d,-t.m21/d,t.m11/d,0,0};
    value.translationX=-(value.m11*t.translationX+value.m21*t.translationY);
    value.translationY=-(value.m12*t.translationX+value.m22*t.translationY);
    if (!std::isfinite(value.m11) || !std::isfinite(value.m12) || !std::isfinite(value.m21) ||
        !std::isfinite(value.m22) || !std::isfinite(value.translationX) || !std::isfinite(value.translationY)) return {};
    return value;
}
AffineTransform boardTransform(const Document& document,const LayerProperties& properties) {
    if (!properties.artboardId) return {};
    const auto* board=findArtboard(document,*properties.artboardId);
    if (!board) throw std::invalid_argument("The layer's artboard is unavailable");
    if (board->geometry) return board->geometry->transform;
    return {1,0,0,1,double(board->region.origin.x),double(board->region.origin.y)};
}
struct Bounds {double left=0,top=0,right=0,bottom=0;bool valid=false;};
void addPoint(Bounds& bounds,double x,double y) {
    if (!std::isfinite(x) || !std::isfinite(y)) throw std::invalid_argument("A layer transform exceeds the coordinate range");
    if (!bounds.valid) {bounds={x,y,x,y,true};return;}
    bounds.left=std::min(bounds.left,x);bounds.right=std::max(bounds.right,x);
    bounds.top=std::min(bounds.top,y);bounds.bottom=std::max(bounds.bottom,y);
}
void addTransformed(Bounds& result,const Bounds& local,const AffineTransform& transform) {
    for (double x:{local.left,local.right}) for (double y:{local.top,local.bottom})
        addPoint(result,transform.m11*x+transform.m21*y+transform.translationX,
                        transform.m12*x+transform.m22*y+transform.translationY);
}
struct FrameSource {const Asset* asset=nullptr;const ::RasterLayer* videoPixels=nullptr;bool blankVideo=false;};
FrameSource frameSource(const Document& document,const Layer& layer,FrameIndex frame) {
    const auto* asset=resolveAssetAt(document,layer,frame);
    if (!asset) throw std::invalid_argument("A layer frame has no source asset");
    if (const auto* video=std::get_if<VideoLayer>(&layer)) {
        const auto* pixels=resolveVideoFrameAt(document,*video,frame);
        const auto* source=std::get_if<VideoAsset>(asset);
        if (!source || source->frames.empty()) throw std::invalid_argument("The video contains no source frame");
        return {asset,pixels ? pixels : &source->frames.front(),!pixels};
    }
    return {asset,nullptr,false};
}
Bounds localBounds(const Document& document,const FrameSource& source,const AppearanceBakeLimits& limits) {
    if (source.videoPixels) return {0,0,double(source.videoPixels->width),double(source.videoPixels->height),true};
    if (const auto* bitmap=std::get_if<RasterAsset>(source.asset))
        return {0,0,double(bitmap->pixels.width),double(bitmap->pixels.height),true};
    if (const auto* vector=std::get_if<VectorAsset>(source.asset))
        return {0,0,double(vector->viewport.width),double(vector->viewport.height),true};
    if (const auto* fill=std::get_if<FillLayerContent>(source.asset))
        return {0,0,double(fill->extent.width),double(fill->extent.height),true};
    if (const auto* chunks=std::get_if<ChunkedRasterAsset>(source.asset)) {
        Bounds bounds;const auto side=document.infiniteCanvas.chunkSize;
        for (const auto& chunk:chunks->chunks) {
            const double x=double(chunk.column)*side,y=double(chunk.row)*side;
            addPoint(bounds,x,y);addPoint(bounds,x+side,y+side);
        }
        return bounds.valid ? bounds : Bounds{0,0,1,1,true};
    }
    if (const auto* linked=std::get_if<LinkedCanvasAsset>(source.asset)) {
        SerializationLimits budget;
        budget.maximumEmbeddedCanvasBytes=std::min(budget.maximumEmbeddedCanvasBytes,limits.maximumInputBytes);
        budget.maximumCanvasPixels=std::min(budget.maximumCanvasPixels,limits.maximumPixels);
        const auto rendered=LinkedAssetResolver::resolve(*linked,budget);
        if (!rendered.ok()) throw std::invalid_argument(rendered.message);
        return {double(rendered.origin.x),double(rendered.origin.y),
            double(rendered.origin.x)+rendered.pixels.width,double(rendered.origin.y)+rendered.pixels.height,true};
    }
    throw std::invalid_argument("A backdrop-dependent or nonvisual layer cannot be flattened independently");
}
CanvasRegion integralBounds(Bounds bounds,double halo) {
    if (!bounds.valid || !std::isfinite(halo) || halo<0) throw std::invalid_argument("Invalid layer bounds");
    const double left=std::floor(bounds.left-halo),top=std::floor(bounds.top-halo);
    const double right=std::ceil(bounds.right+halo),bottom=std::ceil(bounds.bottom+halo);
    constexpr auto low=std::numeric_limits<std::int32_t>::min();
    constexpr auto high=std::numeric_limits<std::int32_t>::max();
    if (left<low || top<low || right>high || bottom>high || right<=left || bottom<=top ||
        right-left>high || bottom-top>high)
        throw std::invalid_argument("The flattened layer exceeds the document coordinate range");
    return {{static_cast<std::int32_t>(left),static_cast<std::int32_t>(top)},
            {static_cast<std::int32_t>(right-left),static_cast<std::int32_t>(bottom-top)}};
}
bool hasMasks(const LayerAppearance& a) {
    return a.rasterMask || a.vectorMask || a.filterMask || !a.maskStack.empty();
}
bool hasEnabledFilters(const LayerAppearance& a) {
    return std::ranges::any_of(a.filters,[](const auto& item){return item.enabled && item.opacity>0;});
}
std::uint64_t addCost(std::uint64_t a,std::uint64_t b,std::uint64_t limit) {
    if (a>limit || b>limit-a) throw std::invalid_argument("Appearance flattening exceeds its input budget");
    return a+b;
}
// Count all copied source data before creating the detached rendering input.
// Vector commands carry a conservative curve-work charge independent of UI.
std::pair<std::uint64_t,std::uint64_t> assetCost(const Asset& asset,std::uint64_t limit) {
    return std::visit([&](const auto& value)->std::pair<std::uint64_t,std::uint64_t> {
        using T=std::decay_t<decltype(value)>;
        std::uint64_t bytes=sizeof(T),work=1;
        const auto pixels=[&](const ::RasterLayer& raster) {
            if (raster.pixels.size()>limit/sizeof(std::uint32_t)) throw std::invalid_argument("Flattening input is too large");
            bytes=addCost(bytes,raster.pixels.size()*sizeof(std::uint32_t),limit);
        };
        if constexpr (std::is_same_v<T,RasterAsset>) pixels(value.pixels);
        else if constexpr (std::is_same_v<T,ChunkedRasterAsset>) for (const auto& chunk:value.chunks) pixels(chunk.pixels);
        else if constexpr (std::is_same_v<T,VectorAsset>) {
            for (const auto& path:value.paths) {
                if (path.commands.size()>limit/sizeof(PathCommand)) throw std::invalid_argument("Vector input is too large");
                bytes=addCost(bytes,path.commands.size()*sizeof(PathCommand),limit);
                for (const auto& command:path.commands) work=addCost(work,
                    std::holds_alternative<QuadraticTo>(command) || std::holds_alternative<CubicTo>(command) ? 1024 : 1,limit);
            }
            if (value.shape) {
                if (value.shape->nodes.size()>limit/sizeof(ShapeExpressionNode)) throw std::invalid_argument("Shape input is too large");
                bytes=addCost(bytes,value.shape->nodes.size()*sizeof(ShapeExpressionNode),limit);
                work=addCost(work,value.shape->nodes.size(),limit);
            }
        } else if constexpr (std::is_same_v<T,LinkedCanvasAsset>) bytes=addCost(bytes,value.document.size(),limit);
        else if constexpr (std::is_same_v<T,FillLayerContent>) {
            if (value.stops.size()>limit/sizeof(FillGradientStop)) throw std::invalid_argument("Fill input is too large");
            bytes=addCost(bytes,value.stops.size()*sizeof(FillGradientStop),limit);
        }
        return {bytes,work};
    },asset);
}
// Copy only the source and referenced mask/pattern assets. The synthetic
// document has no groups, siblings, file handles or borrowed mutable state.
Document detachedFrame(const Document& original,const Layer& layer,FrameIndex frame,
                       const FrameSource& source,CanvasRegion region,AppearanceBakeKind kind,
                       const AppearanceBakeLimits& limits,std::uint64_t& complexity) {
    Document copy;copy.formatVersion={CurrentFormatMajor,CurrentFormatMinor};
    copy.canvasMode=CanvasMode::Infinite;copy.infiniteCanvas={region.origin,original.infiniteCanvas.chunkSize};
    copy.extent=region.extent;
    auto properties=layerProperties(layer);
    properties.transform=sampleLayerAt(original,layer,frame).transform;
    properties.visible=true;properties.opacity=1;properties.motion.clear();properties.frameRange.reset();
    const auto board=boardTransform(original,properties);
    properties.artboardId.reset();properties.appearance.clippedToBelow=false;
    if (kind==AppearanceBakeKind::Masks) properties.appearance.styles.effects.clear();
    const auto moveUnlinked=[&](LayerMask& mask) {
        if (!mask.linkedToLayer) mask.transform=compose(board,mask.transform);
    };
    for (auto* mask:{&properties.appearance.rasterMask,&properties.appearance.vectorMask,&properties.appearance.filterMask})
        if (*mask) moveUnlinked(**mask);
    for (auto& entry:properties.appearance.maskStack) moveUnlinked(entry.mask);

    const auto sourceId=assetId(*source.asset);
    std::unordered_set<std::string> copied;
    std::uint64_t bytes=0;complexity=1;
    const auto append=[&](const Asset& asset) {
        if (!copied.insert(assetId(asset)).second) return;
        const auto [size,work]=assetCost(asset,limits.maximumInputBytes);
        bytes=addCost(bytes,size,limits.maximumInputBytes);
        complexity=addCost(complexity,work,limits.maximumWork);
        copy.assets.push_back(asset);
    };
    if (source.videoPixels) {
        if (source.videoPixels->pixels.size()>limits.maximumInputBytes/sizeof(std::uint32_t))
            throw std::invalid_argument("Video frame exceeds the input budget");
        auto pixels=*source.videoPixels;
        if (source.blankVideo) std::fill(pixels.pixels.begin(),pixels.pixels.end(),0);
        append(RasterAsset{sourceId,std::move(pixels)});
    } else append(*source.asset);
    if (const auto* fill=std::get_if<FillLayerContent>(source.asset);fill && !fill->patternAssetId.empty()) {
        const auto* pattern=findAsset(original,fill->patternAssetId);
        if (!pattern) throw std::invalid_argument("The fill pattern is unavailable");
        append(*pattern);
    }
    const auto appendMask=[&](const LayerMask& mask) {
        const auto* asset=findAsset(original,mask.assetId);
        if (!asset) throw std::invalid_argument("A layer mask is unavailable");
        append(*asset);
        const auto feather=std::uint64_t(std::ceil(mask.featherRadius*6))+1;
        complexity=addCost(complexity,feather,limits.maximumWork);
    };
    for (const auto* mask:{&properties.appearance.rasterMask,&properties.appearance.vectorMask,&properties.appearance.filterMask})
        if (*mask) appendMask(**mask);
    for (const auto& entry:properties.appearance.maskStack) appendMask(entry.mask);
    if (hasEnabledFilters(properties.appearance) &&
        (std::holds_alternative<ChunkedRasterAsset>(*source.asset) || std::holds_alternative<LinkedCanvasAsset>(*source.asset)))
        throw std::invalid_argument("The layer's filtered source cannot yet be rasterized safely");
    if (std::holds_alternative<VectorAsset>(*source.asset))
        copy.layers.emplace_back(StaticVectorLayer{std::move(properties),StaticSource{sourceId}});
    else copy.layers.emplace_back(StaticBitmapLayer{std::move(properties),StaticSource{sourceId}});
    return copy;
}
} // namespace

AppearanceBakeResult AppearanceBake::execute(const Document& document,AppearanceBakeKind kind,const AppearanceBakeLimits& limits) const {
    AppearanceBakeResult result;result.sourceRevision=document.authorship.revision();
    if (document.colorEncoding) {result.error="native color channels require a color-aware appearance bake";return result;}
    if ((kind!=AppearanceBakeKind::Masks && kind!=AppearanceBakeKind::Effects) || !limits.maximumLayers ||
        !limits.maximumFrames || !limits.maximumPixels || !limits.maximumInputBytes || !limits.maximumWork ||
        document.layers.size()>limits.maximumLayers) return {{},{},{},"Invalid appearance flattening limits"};
    if (!validate(document).ok()) return {{},{},{},"The document is invalid"};
    try {
        std::uint64_t remainingFrames=limits.maximumFrames,remainingPixels=limits.maximumPixels,remainingWork=limits.maximumWork;
        for (const auto& layer:document.layers) {
            const auto& properties=layerProperties(layer);const auto& appearance=properties.appearance;
            if (layerRole(layer)!=LayerRole::Artwork ||
                (kind==AppearanceBakeKind::Masks ? !hasMasks(appearance) : appearance.styles.effects.empty())) continue;
            if (document.relations.locks.effective(document,properties.id)!=LayerLock::None) {
                result.lockedLayers.push_back(properties.id);continue;
            }
            const bool animated=keyframedLayerSource(layer) || std::holds_alternative<VideoLayer>(layer) || !properties.motion.empty();
            const FrameIndex first=properties.frameRange ? properties.frameRange->firstFrame : 0;
            const FrameIndex last=properties.frameRange ? properties.frameRange->lastFrame : document.timeline.frameCount-1;
            const std::uint64_t count=animated ? std::uint64_t(last)-first+1 : 1;
            if (count>remainingFrames) throw std::invalid_argument("Appearance flattening exceeds its frame budget");
            remainingFrames-=count;
            Bounds world;double halo=0;
            if (kind==AppearanceBakeKind::Effects) for (const auto& effect:appearance.styles.effects) if (effect.enabled)
                halo=std::max(halo,3*effect.radius+std::max(std::abs(effect.offsetX),std::abs(effect.offsetY))+2);
            for (std::uint64_t n=0;n<count;++n) {
                const auto frame=static_cast<FrameIndex>(std::uint64_t(first)+n);
                const auto source=frameSource(document,layer,frame);
                addTransformed(world,localBounds(document,source,limits),sampleLayerAt(document,layer,frame).transform);
            }
            const auto region=integralBounds(world,halo);
            const auto pixels=std::uint64_t(region.extent.width)*std::uint64_t(region.extent.height);
            if (pixels>remainingPixels/count) throw std::invalid_argument("Appearance flattening exceeds its output-pixel budget");
            remainingPixels-=pixels*count;
            auto baked=AppearanceBakeLayer{properties.id,properties,animated,{}};
            const auto inverseBoard=inverse(boardTransform(document,properties));
            if (!inverseBoard) throw std::invalid_argument("The artboard transform cannot be inverted");
            baked.properties.transform=compose(*inverseBoard,{1,0,0,1,double(region.origin.x),double(region.origin.y)});
            // Motion geometry has been captured at each integer frame; retain
            // only opacity and interpolation so it is not applied twice.
            for (auto& key:baked.properties.motion) {
                key.value.position={};key.value.anchor={};key.value.scale={1,1};key.value.rotationDegrees=0;
            }
            auto& target=baked.properties.appearance;
            target.rasterMask.reset();target.vectorMask.reset();target.filterMask.reset();
            target.maskStack.clear();target.maskStackEnabled=true;target.filters.clear();
            if (kind==AppearanceBakeKind::Effects) {target.styles.effects.clear();target.fillOpacity=1;}
            baked.frames.reserve(static_cast<std::size_t>(count));
            for (std::uint64_t n=0;n<count;++n) {
                const auto frame=static_cast<FrameIndex>(std::uint64_t(first)+n);
                const auto source=frameSource(document,layer,frame);
                std::uint64_t complexity=0;
                auto copy=detachedFrame(document,layer,frame,source,region,kind,limits,complexity);
                if (complexity>remainingWork || pixels>remainingWork/complexity)
                    throw std::invalid_argument("Appearance flattening exceeds its rendering-work budget");
                remainingWork-=pixels*complexity;
                const FrameRenderTileRequest request{region,region.extent,RasterSampling::Nearest};
                auto rendered=renderFrameLayerTiles(copy,0,0,{request});
                if (!rendered.ok() || rendered.tiles.size()!=1)
                    throw std::invalid_argument(rendered.message.empty() ? "Cannot flatten layer appearance" : rendered.message);
                baked.frames.push_back({frame,std::move(rendered.tiles.front().pixels)});
            }
            result.layers.push_back(std::move(baked));
        }
        return result;
    } catch (const std::bad_alloc&) {return {{},{},{},"Insufficient memory to flatten layer appearance"};}
      catch (const std::exception& error) {return {{},{},{},error.what()};}
}

AppearanceBakeCommitPlan AppearanceBakeMaterializer::execute(const Document& document,AppearanceBakeResult baked,std::string prefix) const {
    AppearanceBakeCommitPlan plan;plan.sourceRevision=baked.sourceRevision;
    if (!baked.ok()) {plan.error=std::move(baked.error);return plan;}
    if (baked.sourceRevision!=document.authorship.revision() || prefix.empty() || prefix.size()>4096) {
        plan.error="The bake identity or source revision is invalid";return plan;
    }
    try {
        plan.layers=document.layers;
        std::unordered_map<std::string,std::size_t> positions;
        for (std::size_t i=0;i<plan.layers.size();++i) positions.emplace(layerProperties(plan.layers[i]).id,i);
        std::unordered_set<std::string> replaced,identities,candidates,retained;
        for (const auto& asset:document.assets) identities.insert(assetId(asset));
        for (const auto& asset:document.audioAssets) identities.insert(asset.id);
        const auto gather=[](const Layer& layer,std::unordered_set<std::string>& ids) {
            if (const auto* source=staticLayerSource(layer)) ids.insert(source->assetId);
            const auto& appearance=layerProperties(layer).appearance;
            for (const auto* mask:{&appearance.rasterMask,&appearance.vectorMask,&appearance.filterMask})
                if (*mask) ids.insert((*mask)->assetId);
            for (const auto& entry:appearance.maskStack) ids.insert(entry.mask.assetId);
            if (const auto* video=std::get_if<VideoLayer>(&layer))
                for (const auto& frame:video->playback.editedFrames) ids.insert(frame.assetId);
            if (const auto* dynamic=std::get_if<DynamicBitmapLayer>(&layer)) {
                for (const auto& frame:dynamic->originalFrames) ids.insert(frame.assetId);
                if (dynamic->sourceFootage) for (const auto& id:dynamic->sourceFootage->frames) ids.insert(id);
            }
        };
        for (const auto& entry:baked.layers) {
            const auto found=positions.find(entry.layerId);
            if (found==positions.end() || !replaced.insert(entry.layerId).second || entry.frames.empty() ||
                entry.properties.id!=entry.layerId || document.relations.locks.effective(document,entry.layerId)!=LayerLock::None)
                throw std::invalid_argument("A baked layer is absent, duplicated or locked");
            gather(document.layers[found->second],candidates);
        }
        std::map<FrameIndex,std::vector<Keyframe>> frames;
        for (const auto& frame:document.frames) for (const auto& key:frame.keyframes) {
            if (replaced.contains(key.layerId)) candidates.insert(key.assetId);
            else frames[frame.index].push_back(key);
        }
        std::uint64_t next=0;
        for (auto& entry:baked.layers) {
            std::vector<FrameIndex> indices;
            std::string firstAsset;
            for (auto& frame:entry.frames) {
                if (frame.frame>=document.timeline.frameCount || frame.pixels.width<=0 || frame.pixels.height<=0 ||
                    std::uint64_t(frame.pixels.width)*frame.pixels.height!=frame.pixels.pixels.size())
                    throw std::invalid_argument("A baked frame is invalid");
                std::string id;
                do {
                    if (next==std::numeric_limits<std::uint64_t>::max()) throw std::invalid_argument("Asset identity space exhausted");
                    id=prefix+"-"+std::to_string(++next);
                } while (!identities.insert(id).second);
                if (firstAsset.empty()) firstAsset=id;
                if (entry.animated) {
                    if (!indices.empty() && frame.frame<=indices.back()) throw std::invalid_argument("Baked frames are not ordered");
                    if (indices.empty() && frame.frame!=0) {indices.push_back(0);frames[0].push_back({entry.layerId,id});}
                    indices.push_back(frame.frame);frames[frame.frame].push_back({entry.layerId,id});
                } else if (entry.frames.size()!=1) throw std::invalid_argument("A static bake contains multiple frames");
                plan.addedAssets.push_back({std::move(id),std::move(frame.pixels)});
            }
            auto& output=plan.layers[positions.at(entry.layerId)];
            if (entry.animated) output=DynamicBitmapLayer{std::move(entry.properties),KeyframedSource{std::move(indices)}};
            else output=StaticBitmapLayer{std::move(entry.properties),StaticSource{std::move(firstAsset)}};
        }
        plan.frames.reserve(frames.size());
        for (auto& [index,keys]:frames) {
            if (keys.empty()) continue;
            std::ranges::sort(keys,{},&Keyframe::layerId);
            plan.frames.push_back({index,std::move(keys)});
        }
        if (document.workPathAssetId) retained.insert(*document.workPathAssetId);
        for (const auto& layer:plan.layers) gather(layer,retained);
        for (const auto& frame:plan.frames) for (const auto& key:frame.keyframes) retained.insert(key.assetId);
        // Even a currently unreferenced fill is document-owned and must keep
        // its pattern so later editing or serialization stays valid.
        for (const auto& asset:document.assets)
            if (const auto* fill=std::get_if<FillLayerContent>(&asset);fill && !fill->patternAssetId.empty())
                retained.insert(fill->patternAssetId);
        for (const auto& asset:document.assets)
            if (candidates.contains(assetId(asset)) && !retained.contains(assetId(asset)))
                plan.removedAssets.push_back(assetId(asset));
        const SerializationLimits format;
        if (document.assets.size()-plan.removedAssets.size()+plan.addedAssets.size()>format.maximumAssets)
            throw std::invalid_argument("Flattened frames exceed the document asset limit");
        return plan;
    } catch (const std::bad_alloc&) {plan.error="Insufficient memory to prepare flattened layers";}
      catch (const std::exception& error) {plan.error=error.what();}
    plan.layers.clear();plan.frames.clear();plan.addedAssets.clear();plan.removedAssets.clear();return plan;
}
} // namespace iiSharedCanvas
