#include "Document/SelectionLayerRelations.h"
#include "Document/Document.h"
#include "Document/CanvasAffine_p.hpp"
#include "Document/LayerMaskValidation_p.hpp"
#include "Bitmap/TiledMask.h"
#include <algorithm>
#include <cmath>
#include <tuple>
#include <unordered_map>
#include <unordered_set>

namespace iiSharedCanvas {
namespace {
// No caller-owned mutable wrapper is retained when a mask enters a tree.
bool validGroupMask(const std::optional<LayerGroupMask> &mask)
{
    return !mask || (mask->coverage && bool(*mask->coverage) && std::isfinite(mask->density) &&
                     mask->density >= 0 && mask->density <= 1 &&
                     canvas_affine_detail::invertible(mask->transform));
}
// Group vector masks are document-space values; the document validates the
// referenced asset separately when it publishes the complete relationship.
bool validGroupVectorMask(const std::optional<LayerMask> &mask)
{
    if (!mask) return true;
    const auto unit=[](double v){return std::isfinite(v) && v>=0 && v<=1;};
    return !mask->assetId.empty() && !mask->linkedToLayer && unit(mask->density) &&
        unit(mask->outsideCoverage) && std::isfinite(mask->featherRadius) &&
        mask->featherRadius>=0 && mask->featherRadius<=128 &&
        static_cast<unsigned>(mask->channel)<=static_cast<unsigned>(MaskChannel::Alpha) &&
        canvas_affine_detail::invertible(mask->transform);
}
void detachGroupMask(std::optional<LayerGroupMask> &mask)
{
    if (mask) mask->coverage=std::make_shared<const TiledMask>(*mask->coverage);
}
}
std::string validateLayerGroupAppearance(const LayerGroupAppearance &appearance)
{
    const auto unit=[](double value) { return std::isfinite(value) && value>=0 && value<=1; };
    if (!unit(appearance.opacity) || !unit(appearance.fillOpacity) ||
        appearance.blendMode==RasterBlendMode::DestinationOut ||
        static_cast<unsigned>(appearance.blendMode)>static_cast<unsigned>(RasterBlendMode::Dissolve))
        return "invalid group opacity or blend mode";
    if (auto error=validateLayerStyleStack(appearance.styles); !error.empty()) return error;
    if (appearance.blendIf) {
        const auto range=[&](const BlendIfRange &r) {
            return unit(r.black) && unit(r.blackFade) && unit(r.whiteFade) && unit(r.white) &&
                r.black<=r.blackFade && r.blackFade<=r.whiteFade && r.whiteFade<=r.white;
        };
        if (static_cast<unsigned>(appearance.blendIf->channel)>static_cast<unsigned>(BlendIfChannel::Blue) ||
            !range(appearance.blendIf->source) || !range(appearance.blendIf->backdrop))
            return "invalid group Blend If ranges";
    }
    return {};
}
bool LayerGroupMask::operator==(const LayerGroupMask &other) const
{
    const auto &a=transform, &b=other.transform;
    return enabled==other.enabled && inverted==other.inverted && density==other.density &&
           a.m11==b.m11 && a.m12==b.m12 && a.m21==b.m21 && a.m22==b.m22 &&
           a.translationX==b.translationX && a.translationY==b.translationY &&
           bool(coverage)==bool(other.coverage) &&
           (!coverage || coverage==other.coverage || coverage->equivalent(*other.coverage));
}
bool NamedSelectionChannel::operator==(const NamedSelectionChannel &other) const
{
    return id == other.id && name == other.name && bool(mask) == bool(other.mask) &&
           (!mask || mask==other.mask || mask->equivalent(*other.mask));
}
bool SelectionChannelStore::insert(NamedSelectionChannel channel)
{
    if (channel.id.empty() || !channel.mask || !*channel.mask || find(channel.id)) return false;
    // Detach the wrapper from a caller-held mutable shared_ptr while keeping
    // its underlying immutable sparse tile storage shared.
    channel.mask=std::make_shared<const TiledMask>(*channel.mask);
    channels_.push_back(std::move(channel)); return true;
}
bool SelectionChannelStore::replace(std::string_view id, NamedSelectionChannel channel)
{
    if (channel.id != id || !channel.mask || !*channel.mask) return false;
    const auto at=std::find_if(channels_.begin(),channels_.end(),[&](const auto &v){return v.id==id;});
    if (at==channels_.end()) return false;
    channel.mask=std::make_shared<const TiledMask>(*channel.mask);
    *at=std::move(channel); return true;
}
bool SelectionChannelStore::rename(std::string_view id, std::string name)
{
    const auto at=std::find_if(channels_.begin(),channels_.end(),[&](const auto &v){return v.id==id;});
    if (at==channels_.end()) return false; at->name=std::move(name); return true;
}
bool SelectionChannelStore::erase(std::string_view id)
{
    const auto at=std::find_if(channels_.begin(),channels_.end(),[&](const auto &v){return v.id==id;});
    if (at==channels_.end()) return false; channels_.erase(at); return true;
}
const NamedSelectionChannel *SelectionChannelStore::find(std::string_view id) const noexcept
{
    const auto at=std::find_if(channels_.begin(),channels_.end(),[&](const auto &v){return v.id==id;});
    return at==channels_.end()?nullptr:&*at;
}

const LayerGroup *LayerGroupTree::find(std::string_view id) const noexcept
{
    if (!index_) return nullptr;
    const auto at=index_->find(id);
    return at==index_->end() ? nullptr : &groups_[at->second];
}
bool LayerGroupTree::insert(LayerGroup group)
{
    if (group.id.empty() || find(group.id) || (!group.parentId.empty() && !find(group.parentId)) ||
        (group.mode!=LayerGroupMode::PassThrough && group.mode!=LayerGroupMode::Isolated) ||
        !validGroupMask(group.mask) || !validGroupVectorMask(group.vectorMask) ||
        !validateLayerGroupAppearance(group.appearance).empty()) return false;
    detachGroupMask(group.mask);
    if (!index_) index_=std::make_shared<GroupIndex>();
    else if (index_.use_count()!=1) index_=std::make_shared<GroupIndex>(*index_);
    auto [entry,inserted]=index_->emplace(group.id,groups_.size());
    if (!inserted) return false;
    try { groups_.push_back(std::move(group)); }
    catch (...) { index_->erase(entry); throw; }
    if (!groups_.back().emptyAboveLayerId.empty()) ++anchorCount_;
    return true;
}
bool LayerGroupTree::erase(std::string_view id)
{
    if (!index_) return false;
    auto at=index_->find(id);
    if (at==index_->end() || std::any_of(groups_.begin(),groups_.end(),[&](const auto &g){return g.parentId==id;}) ||
        std::any_of(memberships_.begin(),memberships_.end(),[&](const auto &m){return m.groupId==id;})) return false;
    const auto position=at->second;
    // Empty siblings may reference this row. Relink them to its former
    // predecessor rather than leaving dangling references after deletion.
    const auto predecessor=groups_[position].emptyAboveLayerId;
    for (auto &candidate:groups_) if (candidate.id!=id && candidate.emptyAboveLayerId==id) {
        candidate.emptyAboveLayerId=predecessor;
        if (predecessor.empty()) --anchorCount_;
    }
    if (index_.use_count()!=1) index_=std::make_shared<GroupIndex>(*index_);
    at=index_->find(id);
    if (!groups_[position].emptyAboveLayerId.empty()) --anchorCount_;
    groups_.erase(groups_.begin()+static_cast<std::ptrdiff_t>(position)); index_->erase(at);
    for (auto i=position;i<groups_.size();++i) index_->find(groups_[i].id)->second=i;
    return true;
}
bool LayerGroupTree::rename(std::string_view id,std::string name)
{
    if (!index_) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false;
    groups_[at->second].name=std::move(name);
    return true;
}
bool LayerGroupTree::descendsFrom(std::string_view id, std::string_view ancestor) const noexcept
{
    if (id.empty() || ancestor.empty() || !find(id) || !find(ancestor)) return false;
    for (std::size_t n=0; !id.empty() && n<=groups_.size(); ++n) {
        if (id==ancestor) return true;
        const auto *group=find(id); if (!group) return false; id=group->parentId;
    }
    return false;
}
bool LayerGroupTree::setParent(std::string_view id, std::string parent)
{
    if (!index_) return false;
    const auto at=index_->find(id);
    if (at==index_->end() || (!parent.empty() && (!find(parent) || descendsFrom(parent,id)))) return false;
    auto &group=groups_[at->second];
    const auto *anchorGroup=find(group.emptyAboveLayerId);
    const auto anchorParent=anchorGroup ? std::string_view(anchorGroup->parentId) : groupOf(group.emptyAboveLayerId);
    if (!group.emptyAboveLayerId.empty() && anchorParent!=parent) {
        group.emptyAboveLayerId.clear(); --anchorCount_;
    }
    for (auto &candidate:groups_) if (candidate.id!=id && candidate.emptyAboveLayerId==id && candidate.parentId!=parent) {
        candidate.emptyAboveLayerId.clear(); --anchorCount_;
    }
    group.parentId=std::move(parent); return true;
}
bool LayerGroupTree::setMode(std::string_view id, LayerGroupMode mode)
{
    if (!index_) return false;
    const auto at=index_->find(id);
    if (at==index_->end() || (mode!=LayerGroupMode::PassThrough && mode!=LayerGroupMode::Isolated)) return false;
    groups_[at->second].mode=mode; return true;
}
bool LayerGroupTree::setVisible(std::string_view id, bool visible)
{
    if (!index_) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false; groups_[at->second].visible=visible; return true;
}
bool LayerGroupTree::setMask(std::string_view id, std::optional<LayerGroupMask> mask)
{
    if (!index_ || !validGroupMask(mask)) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false;
    detachGroupMask(mask);
    groups_[at->second].mask=std::move(mask); return true;
}
bool LayerGroupTree::setVectorMask(std::string_view id, std::optional<LayerMask> mask)
{
    if (!index_ || !validGroupVectorMask(mask)) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false;
    groups_[at->second].vectorMask=std::move(mask); return true;
}
bool LayerGroupTree::setAppearance(std::string_view id, LayerGroupAppearance appearance)
{
    if (!index_ || !validateLayerGroupAppearance(appearance).empty()) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false;
    groups_[at->second].appearance=std::move(appearance);
    return true;
}
bool LayerGroupTree::setEmptyGroupAnchor(std::string_view id, std::string layer)
{
    if (!index_) return false;
    const auto at=index_->find(id);
    if (at==index_->end()) return false;
    auto &anchor=groups_[at->second].emptyAboveLayerId;
    if (anchor.empty() && !layer.empty()) ++anchorCount_;
    if (!anchor.empty() && layer.empty()) --anchorCount_;
    anchor=std::move(layer);
    return true;
}
bool LayerGroupTree::assign(std::string layer, std::string group)
{
    if (layer.empty() || (!group.empty() && !find(group))) return false;
    const auto at=std::lower_bound(memberships_.begin(),memberships_.end(),layer,
        [](const auto &m,const auto &id){return m.layerId<id;});
    if (at!=memberships_.end() && at->layerId==layer) {
        if (group.empty()) memberships_.erase(at); else at->groupId=group;
    } else if (!group.empty()) memberships_.insert(at,{layer,group});
    // Only clear anchors after the membership operation succeeds, so an
    // allocation failure cannot leave a partially changed detached tree.
    if (anchorCount_) for (auto &candidate:groups_)
        if (candidate.emptyAboveLayerId==layer && candidate.parentId!=group) {
            candidate.emptyAboveLayerId.clear(); --anchorCount_;
        }
    return true;
}
std::string_view LayerGroupTree::groupOf(std::string_view layer) const noexcept
{
    const auto at=std::lower_bound(memberships_.begin(),memberships_.end(),layer,
        [](const auto &m,auto id){return m.layerId<id;});
    return at!=memberships_.end() && at->layerId==layer ? std::string_view(at->groupId) : std::string_view{};
}

bool LayerLinkGraph::connect(std::string first, std::string second)
{
    if (first.empty() || second.empty() || first==second) return false;
    if (second<first) std::swap(first,second);
    const auto key=std::tie(first,second);
    const auto at=std::lower_bound(edges_.begin(),edges_.end(),key,
        [](const auto &edge,const auto &value){return std::tie(edge.first,edge.second)<value;});
    if (at!=edges_.end() && at->first==first && at->second==second) return false;
    edges_.insert(at,{std::move(first),std::move(second)});
    return true;
}
bool LayerLinkGraph::disconnect(std::string_view first, std::string_view second)
{
    if (second<first) std::swap(first,second);
    const auto key=std::tie(first,second);
    const auto at=std::lower_bound(edges_.begin(),edges_.end(),key,
        [](const auto &edge,const auto &value){return std::tie(edge.first,edge.second)<value;});
    if (at==edges_.end() || at->first!=first || at->second!=second) return false;
    edges_.erase(at); return true;
}
void LayerLinkGraph::removeLayer(std::string_view id)
{
    const std::string key(id);
    std::erase_if(edges_,[&](const LayerLink &edge){return edge.first==key || edge.second==key;});
}
void LayerLinkGraph::removeNodePreservingLinks(std::string_view id)
{
    std::vector<std::string> neighbors;
    for (const auto &edge:edges_) {
        if (edge.first==id) neighbors.push_back(edge.second);
        else if (edge.second==id) neighbors.push_back(edge.first);
    }
    // Stage every allocation and edit on a copy so an allocation failure
    // cannot leave the caller with a partially disconnected component.
    LayerLinkGraph staged=*this;
    staged.removeLayer(id);
    if (neighbors.size()<2) {edges_.swap(staged.edges_);return;}
    // Discover surviving components before inserting any edges, so borrowed
    // views remain valid and high-degree groups do not rescan the graph for
    // every former neighbor.
    std::unordered_map<std::string_view,std::vector<std::string_view>> adjacency;
    for (const auto &edge:staged.edges_) {
        adjacency[edge.first].push_back(edge.second); adjacency[edge.second].push_back(edge.first);
    }
    std::unordered_set<std::string_view> visited;
    std::vector<std::string> representatives;
    for (const auto &neighbor:neighbors) {
        if (visited.contains(neighbor)) continue;
        representatives.push_back(neighbor);
        std::vector<std::string_view> pending{neighbor};
        while (!pending.empty()) {
            const auto current=pending.back();pending.pop_back();
            if (!visited.insert(current).second) continue;
            if (const auto found=adjacency.find(current);found!=adjacency.end())
                pending.insert(pending.end(),found->second.begin(),found->second.end());
        }
    }
    for (std::size_t i=1;i<representatives.size();++i) (void)staged.connect(representatives.front(),representatives[i]);
    edges_.swap(staged.edges_);
}
bool LayerLinkGraph::connected(std::string_view first, std::string_view second) const noexcept
{
    if (second<first) std::swap(first,second);
    const auto key=std::tie(first,second);
    const auto at=std::lower_bound(edges_.begin(),edges_.end(),key,
        [](const auto &edge,const auto &value){return std::tie(edge.first,edge.second)<value;});
    return at!=edges_.end() && at->first==first && at->second==second;
}
std::vector<std::string> LayerLinkGraph::component(std::string_view id) const
{
    // Build adjacency once; rescanning every edge for every discovered
    // vertex makes a connected chain quadratic in its length.
    std::unordered_map<std::string_view,std::vector<std::string_view>> adjacency;
    for (const auto &edge:edges_) {
        adjacency[edge.first].push_back(edge.second);
        adjacency[edge.second].push_back(edge.first);
    }
    std::unordered_set<std::string_view> visited;
    std::vector<std::string_view> pending{id};
    while (!pending.empty()) {
        const auto current=pending.back(); pending.pop_back();
        if (!visited.insert(current).second) continue;
        const auto found=adjacency.find(current);
        if (found!=adjacency.end())
            for (const auto neighbour:found->second) if (!visited.contains(neighbour)) pending.push_back(neighbour);
    }
    std::vector<std::string> result; result.reserve(visited.size());
    for (const auto value:visited) result.emplace_back(value);
    std::sort(result.begin(),result.end());
    return result;
}

namespace {
bool setLock(std::vector<LayerLockEntry> &entries,std::string id,LayerLock flags)
{
    if (id.empty() || static_cast<unsigned>(flags)>static_cast<unsigned>(LayerLock::All)) return false;
    const auto at=std::lower_bound(entries.begin(),entries.end(),id,[](const auto &e,const auto &key){return e.id<key;});
    if (at!=entries.end() && at->id==id) {
        if (flags==LayerLock::None) entries.erase(at); else at->flags=flags;
    } else if (flags!=LayerLock::None) entries.insert(at,{std::move(id),flags});
    return true;
}
LayerLock getLock(const std::vector<LayerLockEntry> &entries,std::string_view id) noexcept
{
    const auto at=std::lower_bound(entries.begin(),entries.end(),id,[](const auto &e,auto key){return e.id<key;});
    return at!=entries.end() && at->id==id ? at->flags : LayerLock::None;
}
}
bool LayerLockPolicy::setLayer(std::string id,LayerLock flags) { return setLock(layers_,std::move(id),flags); }
bool LayerLockPolicy::setGroup(std::string id,LayerLock flags) { return setLock(groups_,std::move(id),flags); }
LayerLock LayerLockPolicy::effective(const Document &document,std::string_view layer) const noexcept
{
    return getLock(layers_,layer)|effectiveGroup(document,document.relations.groups.groupOf(layer));
}
LayerLock LayerLockPolicy::effectiveGroup(const Document &document,std::string_view id) const noexcept
{
    auto flags=LayerLock::None;
    for (std::size_t n=0; !id.empty() && n<=document.relations.groups.groups().size(); ++n) {
        flags=flags|getLock(groups_,id);
        const auto *group=document.relations.groups.find(id); if (!group) break; id=group->parentId;
    }
    return flags;
}
LayerLock LayerLockPolicy::assetLocks(const Document &document,std::string_view asset) const
{
    if (layers_.empty() && groups_.empty()) return LayerLock::None;
    LayerLock flags=LayerLock::None;
    for (const auto &reference:assetReferences(document,std::string(asset)))
        if (reference.layerIndex<document.layers.size())
            flags=flags|effective(document,layerProperties(document.layers[reference.layerIndex]).id);
    for (const auto &group:document.relations.groups.groups())
        if (group.vectorMask && group.vectorMask->assetId==asset)
            flags=flags|effectiveGroup(document,group.id);
    return flags;
}
bool SelectionLayerRelations::empty() const noexcept
{
    return selections.channels().empty() && groups.groups().empty() && groups.memberships().empty() &&
           links.edges().empty() && locks.layers().empty() && locks.groups().empty() && slices.empty() && guides.empty();
}
void SelectionLayerRelations::removeLayer(std::string_view id)
{
    for (const auto &group:groups.groups())
        if (group.emptyAboveLayerId==id) groups.setEmptyGroupAnchor(group.id,{});
    groups.assign(std::string(id),{});
    locks.setLayer(std::string(id),LayerLock::None);
    // Deleting an articulation node must not unlink surviving members of
    // its component. Ownership and publication remain with the caller.
    links.removeNodePreservingLinks(id);
    std::erase_if(slices, [&](const auto &slice) { return slice.layerId == id; });
}
void SelectionLayerRelations::renameLayer(std::string_view from,std::string to)
{
    if (from == to) return;
    // The caller may supply a view into one of the stored relationships.
    // Retargeting must not invalidate or change the identity used below.
    const std::string source(from);
    from=source;
    const std::string group(groups.groupOf(from));
    std::vector<std::string> anchored;
    for (const auto &item:groups.groups())
        if (item.emptyAboveLayerId==from) anchored.push_back(item.id);
    LayerLock lock=LayerLock::None;
    for (const auto &entry:locks.layers()) if (entry.id==from) { lock=entry.flags; break; }
    const auto existing=links.edges();
    // Retarget first so removeLayer cannot discard a surviving slice. The
    // caller owns this detached candidate and publishes it only after validation.
    for (auto &slice:slices) if (slice.layerId==from) slice.layerId=to;
    // Renaming retargets the same edges; it must not synthesize the survivor
    // links that are appropriate when a node is actually deleted.
    links.removeLayer(from);
    removeLayer(from);
    if (!group.empty()) groups.assign(to,group);
    for (const auto &id:anchored) groups.setEmptyGroupAnchor(id,to);
    if (lock!=LayerLock::None) locks.setLayer(to,lock);
    for (const auto &edge:existing)
        if (edge.first==from || edge.second==from)
            links.connect(edge.first==from ? to : edge.first,edge.second==from ? to : edge.second);
}
std::string SelectionLayerRelations::validate(const Document &document) const
{
    if (empty()) return {};
    for (const auto &channel:selections.channels())
        if (channel.id.empty() || !channel.mask || !*channel.mask) return "invalid selection channel";
    // Index IDs once. A per-group scan of the entire layer list becomes
    // quadratic even for a shallow document with independent groups.
    std::unordered_set<std::string_view> layerIds;
    layerIds.reserve(document.layers.size());
    for (const auto &layer:document.layers) layerIds.insert(layerProperties(layer).id);
    std::unordered_set<std::string_view> sliceIds, sliceTargets;
    sliceIds.reserve(slices.size()); sliceTargets.reserve(slices.size());
    for (const auto &slice:slices)
        if (slice.id.empty() || !layerIds.contains(slice.layerId) ||
            !sliceIds.insert(slice.id).second || !sliceTargets.insert(slice.layerId).second)
            return "slice IDs and layer targets must be present and unique";
    std::unordered_set<std::string_view> guideIds;guideIds.reserve(guides.size());
    for (const auto &guide:guides)
        if (guide.id.empty() || !guideIds.insert(guide.id).second || !std::isfinite(guide.position) ||
            (guide.orientation!=GuideOrientation::Vertical && guide.orientation!=GuideOrientation::Horizontal) ||
            (!guide.artboardId.empty() && !findArtboard(document,guide.artboardId)))
            return "guide IDs, orientation, coordinates and artboard scopes must be valid";
    std::unordered_map<std::string_view,std::size_t> groupIds;
    groupIds.reserve(groups.groups().size());
    for (std::size_t i=0;i<groups.groups().size();++i) {
        const auto &group=groups.groups()[i];
        if (!validGroupMask(group.mask)) return "invalid group mask";
        if (!validGroupVectorMask(group.vectorMask)) return "invalid group vector mask";
        if (group.vectorMask) {
            if (document.formatVersion.major!=CurrentFormatMajor || document.formatVersion.minor<47)
                return "group vector masks require format 1.47 or later";
            if (auto error=detail::validateLayerMask(document,group.vectorMask,true); !error.empty()) return error;
        }
        if (group.mask && document.formatVersion.minor<45) {
            const auto &t=group.mask->transform;
            if (t.m11!=1 || t.m12!=0 || t.m21!=0 || t.m22!=1 || t.translationX!=0 || t.translationY!=0)
                return "group mask transforms require format 1.45";
        }
        if (auto error=validateLayerGroupAppearance(group.appearance); !error.empty()) return error;
        if (group.mode==LayerGroupMode::PassThrough && group.appearance!=LayerGroupAppearance{})
            return "group compositing attributes require an isolated group";
        if (group.id.empty() || layerIds.contains(group.id) || !groupIds.emplace(group.id,i).second)
            return "group and layer IDs must be unique and differ";
    }
    for (const auto &membership:groups.memberships())
        if (!layerIds.contains(membership.layerId) || !groupIds.contains(membership.groupId)) return "invalid group membership";
    for (const auto &group:groups.groups()) if (!group.emptyAboveLayerId.empty()) {
        const auto *anchor=groups.find(group.emptyAboveLayerId);
        if (anchor) {
            if (document.formatVersion.major!=CurrentFormatMajor || document.formatVersion.minor<46)
                return "group anchors require document format 1.46 or later";
            if (anchor->parentId!=group.parentId || anchor->id==group.id)
                return "empty group anchor must reference a distinct same-parent row";
            auto next=std::string_view(anchor->emptyAboveLayerId);
            std::size_t steps=0;
            while (const auto *sibling=groups.find(next)) {
                if (sibling->id==group.id || ++steps>groups.groups().size())
                    return "empty group anchors must not form a cycle";
                next=sibling->emptyAboveLayerId;
            }
        } else if (!layerIds.contains(group.emptyAboveLayerId) ||
                   groups.groupOf(group.emptyAboveLayerId)!=group.parentId)
            return "empty group anchor must reference a same-parent row";
    }
    for (const auto &edge:links.edges()) {
        const bool firstGroup=groupIds.contains(edge.first),secondGroup=groupIds.contains(edge.second);
        if ((!layerIds.contains(edge.first) && !firstGroup) || (!layerIds.contains(edge.second) && !secondGroup))
            return "link references a missing layer or group";
        // Earlier readers accept the same wire fields but understand only
        // layer IDs. Mark group endpoints with a new format version so an old
        // reader rejects them explicitly instead of mistaking their contract.
        if ((firstGroup || secondGroup) &&
            (document.formatVersion.major!=CurrentFormatMajor || document.formatVersion.minor<45))
            return "group links require document format 1.45 or later";
    }
    for (const auto &entry:locks.layers()) if (!layerIds.contains(entry.id)) return "lock references a missing layer";
    for (const auto &entry:locks.groups()) if (!groupIds.contains(entry.id)) return "lock references a missing group";
    // Reject broken parent chains and bound recursion before visiting layers.
    for (const auto &group:groups.groups()) {
        auto parent=std::string_view(group.parentId);
        std::size_t depth=1;
        while (!parent.empty()) {
            const auto at=groupIds.find(parent);
            if (at==groupIds.end() || ++depth>256) return "invalid group parent or nesting exceeds the supported depth";
            parent=groups.groups()[at->second].parentId;
        }
    }
    struct Span {
        bool seen=false;
        std::size_t last=0;
        std::optional<std::string_view> artboard;
    };
    std::vector<Span> spans(groups.groups().size());
    // Walk each layer's ancestors once. Every ancestor's descendants must
    // occupy consecutive positions and share one artboard or world scope.
    for (std::size_t i=0;i<document.layers.size();++i) {
        const auto &properties=layerProperties(document.layers[i]);
        const std::optional<std::string_view> scope=properties.artboardId ?
            std::optional<std::string_view>(*properties.artboardId) : std::nullopt;
        auto owner=groups.groupOf(properties.id);
        while (!owner.empty()) {
            const auto found=groupIds.find(owner);
            if (found==groupIds.end()) return "invalid group membership";
            auto &span=spans[found->second];
            if (span.seen && span.last+1!=i) return "group descendants must be contiguous";
            if (span.seen && span.artboard!=scope) return "a group cannot span artboards";
            span.seen=true; span.last=i; span.artboard=scope;
            owner=groups.groups()[found->second].parentId;
        }
    }
    return {};
}
} // namespace iiSharedCanvas
