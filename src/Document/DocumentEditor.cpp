#include "Document/DocumentEditor.h"
#include "Document/CanvasRegion_p.hpp"
#include "File/DocumentFile.h"

#include "Validation/Validation.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <optional>
#include <type_traits>
#include <utility>
#include <unordered_set>

namespace iiSharedCanvas {
namespace {

std::optional<ValidationIssue> firstValidationIssue(const Document &document)
{
    ValidationResult result = validate(document);
    if (result.ok()) {
        return std::nullopt;
    }
    return std::move(result.issues.front());
}

std::size_t insertionIndex(std::size_t requested, std::size_t size) noexcept
{
    return requested == AppendDocumentIndex ? size : requested;
}

template<typename Value>
void moveElement(std::vector<Value> &values,
                 std::size_t sourceIndex,
                 std::size_t destinationIndex)
{
    if (sourceIndex < destinationIndex) {
        std::rotate(values.begin() + static_cast<std::ptrdiff_t>(sourceIndex),
                    values.begin() + static_cast<std::ptrdiff_t>(sourceIndex + 1),
                    values.begin() + static_cast<std::ptrdiff_t>(destinationIndex + 1));
    } else if (sourceIndex > destinationIndex) {
        std::rotate(values.begin() + static_cast<std::ptrdiff_t>(destinationIndex),
                    values.begin() + static_cast<std::ptrdiff_t>(sourceIndex),
                    values.begin() + static_cast<std::ptrdiff_t>(sourceIndex + 1));
    }
}

// An owned asset contributes one level to the codec's nesting budget.
bool validLinkedCanvas(const LinkedCanvasAsset &asset)
{
    SerializationLimits limits;
    if (!limits.maximumEmbeddedCanvasDepth || asset.document.size() > limits.maximumEmbeddedCanvasBytes) return false;
    --limits.maximumEmbeddedCanvasDepth;
    const auto child = decodeIisc(asset.document, limits);
    return child.ok() && asset.frame < child.document.timeline.frameCount;
}

bool sameRaster(const RasterLayer &first, const RasterLayer &second)
{
    return first.width == second.width
        && first.height == second.height
        && first.pixels == second.pixels;
}

// Read the actual alpha rather than its quantized preview when enforcing a
// transparency lock. Invalid detached input is rejected before any swap.
std::optional<double> nativeAlpha(const RasterAsset &asset,
    const std::optional<DocumentColorEncoding> &encoding,std::size_t index) noexcept
{
    if (index>=asset.pixels.pixels.size()) return std::nullopt;
    if (!asset.nativeColor) return double(asset.pixels.pixels[index]>>24)/255.;
    if (!encoding || !documentColorChannels(*encoding) ||
        (encoding->depth!=DocumentSampleDepth::U8 && encoding->depth!=DocumentSampleDepth::U16 &&
         encoding->depth!=DocumentSampleDepth::F32)) return std::nullopt;
    if (!asset.nativeColor->alpha) return 1.;
    const unsigned channels=documentColorChannels(*encoding);
    const unsigned width=encoding->depth==DocumentSampleDepth::U8 ? 1U : encoding->depth==DocumentSampleDepth::U16 ? 2U : 4U;
    const auto stride=std::size_t(channels+1)*width;
    if (asset.pixels.pixels.size()>std::numeric_limits<std::size_t>::max()/stride ||
        asset.nativeColor->samples.size()!=asset.pixels.pixels.size()*stride) return std::nullopt;
    const auto at=index*stride+std::size_t(channels)*width;const auto &samples=asset.nativeColor->samples;
    if (width==1) return double(samples[at])/255.;
    if (width==2) return double(unsigned(samples[at])|(unsigned(samples[at+1])<<8))/65535.;
    const auto bits=std::uint32_t(samples[at])|(std::uint32_t(samples[at+1])<<8)|
        (std::uint32_t(samples[at+2])<<16)|(std::uint32_t(samples[at+3])<<24);
    const auto value=std::bit_cast<float>(bits);
    return std::isfinite(value) && value>=0 && value<=1 ? std::optional<double>{value} : std::nullopt;
}

bool sameTransform(const AffineTransform &first,
                   const AffineTransform &second) noexcept
{
    return first.m11 == second.m11
        && first.m12 == second.m12
        && first.m21 == second.m21
        && first.m22 == second.m22
        && first.translationX == second.translationX
        && first.translationY == second.translationY;
}

std::vector<KeyframePlacement> keyframePlacements(const Document &document,
                                                  const std::string &layerId)
{
    std::vector<KeyframePlacement> placements;
    for (const Frame &frame : document.frames) {
        if (const Keyframe *keyframe = findKeyframe(frame, layerId)) {
            placements.push_back({frame.index, keyframe->assetId});
        }
    }
    return placements;
}

bool sameKeyframes(const std::vector<KeyframePlacement> &first,
                   const std::vector<KeyframePlacement> &second)
{
    return first.size() == second.size()
        && std::equal(first.begin(), first.end(), second.begin(),
                      [](const KeyframePlacement &left,
                         const KeyframePlacement &right) {
                          return left.frame == right.frame
                              && left.assetId == right.assetId;
                      });
}

void removeLayerKeyframes(Document &document, const std::string &layerId)
{
    for (Frame &frame : document.frames) {
        std::erase_if(frame.keyframes, [&layerId](const Keyframe &keyframe) {
            return keyframe.layerId == layerId;
        });
    }
    std::erase_if(document.frames, [](const Frame &frame) {
        return frame.keyframes.empty();
    });
}

void rebuildLayerFrameIndex(Document &document, const std::string &layerId)
{
    Layer *layer = findLayer(document, layerId);
    if (!layer) {
        return;
    }
    auto *source = keyframedLayerSource(*layer);
    if (!source) {
        return;
    }
    source->frameIndices.clear();
    source->frameIndices.reserve(document.frames.size());
    for (const Frame &frame : document.frames) {
        if (findKeyframe(frame, layerId)) {
            source->frameIndices.push_back(frame.index);
        }
    }
}

void renameLayerKeyframes(Document &document,
                          const std::string &from,
                          const std::string &to)
{
    for (Frame &frame : document.frames) {
        bool renamed = false;
        for (Keyframe &keyframe : frame.keyframes) {
            if (keyframe.layerId == from) {
                keyframe.layerId = to;
                renamed = true;
            }
        }
        if (renamed) {
            std::sort(frame.keyframes.begin(), frame.keyframes.end(),
                      [](const Keyframe &left, const Keyframe &right) {
                          return left.layerId < right.layerId;
                      });
        }
    }
}

void insertFrameKeyframe(Document &document,
                         FrameIndex frameIndexValue,
                         Keyframe keyframe)
{
    const auto framePosition = std::lower_bound(
        document.frames.begin(), document.frames.end(), frameIndexValue,
        [](const Frame &frame, FrameIndex index) {
            return frame.index < index;
        });
    if (framePosition != document.frames.end()
        && framePosition->index == frameIndexValue) {
        const auto keyframePosition = std::lower_bound(
            framePosition->keyframes.begin(),
            framePosition->keyframes.end(),
            keyframe.layerId,
            [](const Keyframe &value, const std::string &layerId) {
                return value.layerId < layerId;
            });
        framePosition->keyframes.insert(keyframePosition, std::move(keyframe));
        return;
    }
    document.frames.insert(
        framePosition,
        Frame{frameIndexValue, {std::move(keyframe)}});
}

bool eraseFrameKeyframe(Document &document,
                        FrameIndex frameIndexValue,
                        const std::string &layerId)
{
    const std::optional<std::size_t> ownerPosition = frameIndex(
        document, frameIndexValue);
    if (!ownerPosition) {
        return false;
    }
    Frame &owner = document.frames[*ownerPosition];
    const std::optional<std::size_t> position = keyframeIndex(owner, layerId);
    if (!position) {
        return false;
    }
    owner.keyframes.erase(
        owner.keyframes.begin() + static_cast<std::ptrdiff_t>(*position));
    if (owner.keyframes.empty()) {
        document.frames.erase(
            document.frames.begin() + static_cast<std::ptrdiff_t>(*ownerPosition));
    }
    return true;
}

DocumentEditCode codeForValidationIssue(const ValidationIssue &issue) noexcept
{
    switch (issue.code) {
    case ValidationCode::ContentKindMismatch:
        return DocumentEditCode::AssetKindMismatch;
    case ValidationCode::DuplicateAssetId:
        return DocumentEditCode::DuplicateAssetId;
    case ValidationCode::DuplicateLayerId:
        return DocumentEditCode::DuplicateLayerId;
    case ValidationCode::DuplicateAudioClipId:
        return DocumentEditCode::DuplicateAudioClipId;
    default:
        return DocumentEditCode::ValidationRejected;
    }
}

} // namespace

DocumentEditor::DocumentEditor(Document &value)
{
    bind(value);
}

DocumentEditor::DocumentEditor(DocumentFile &file)
{
    bind(file);
}

DocumentEditResult DocumentEditor::bind(DocumentFile &file)
{
    if (!file.isOpen()) {
        return reject(DocumentEditCode::NotBound, "file", "no working file is open");
    }
    const auto result = bind(*file.boundDocument());
    if (result.ok()) {
        m_file = &file;
        m_fileGeneration = file.bindingGeneration();
    }
    return result;
}

DocumentEditResult DocumentEditor::bind(Document &value)
{
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(value)) {
        return reject(DocumentEditCode::InvalidDocument,
                      issue->path,
                      issue->message);
    }
    m_document = &value;
    m_file = nullptr;
    m_fileGeneration = 0;
    m_revision = 0;
    return unchanged();
}

void DocumentEditor::unbind() noexcept
{
    m_document = nullptr;
    m_file = nullptr;
    m_fileGeneration = 0;
    m_revision = 0;
    m_lastResult = {};
}

bool DocumentEditor::isBound() const noexcept
{
    return m_document != nullptr
        && (!m_file || (m_file->isOpen() && m_fileGeneration == m_file->bindingGeneration()));
}

Document *DocumentEditor::document() noexcept
{
    return m_file ? nullptr : m_document;
}

const Document *DocumentEditor::document() const noexcept
{
    return isBound() ? m_document : nullptr;
}

std::uint64_t DocumentEditor::revision() const noexcept
{
    return m_revision;
}

const DocumentEditResult &DocumentEditor::lastResult() const noexcept
{
    return m_lastResult;
}

DocumentEditResult DocumentEditor::setCanvasExtent(CanvasExtent extent)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setCanvasExtent(extent);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (m_document->extent.width == extent.width
        && m_document->extent.height == extent.height) {
        return unchanged();
    }

    const CanvasExtent prior = m_document->extent;
    m_document->extent = extent;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->extent = prior;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::reframeCanvas(CanvasRegion region)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.reframeCanvas(region); });
    if (!requireValidDocument()) return m_lastResult;
    if (m_document->canvasMode != CanvasMode::Finite)
        return reject(DocumentEditCode::InvalidArgument,"canvasMode","reframing requires a finite canvas");
    const auto x=region.origin.x,y=region.origin.y,w=region.extent.width,h=region.extent.height;
    if (x<0 || y<0 || w<=0 || h<=0 || std::int64_t(x)+w>m_document->extent.width ||
        std::int64_t(y)+h>m_document->extent.height)
        return reject(DocumentEditCode::InvalidArgument,"region","reframe region must lie within the canvas");
    if (x==0 && y==0 && region.extent==m_document->extent) return unchanged();
    // Dissolve samples world coordinates; translating it would change its pattern.
    if (x!=0 || y!=0) for (const auto& layer:m_document->layers) {
        const auto& properties=layerProperties(layer);
        if (properties.blendMode==RasterBlendMode::Dissolve)
            return reject(DocumentEditCode::InvalidArgument,"layers","reframing dissolve layers is unsupported");
    }
    // Copy only structure, not pixel assets. Swap back if validation fails or throws.
    auto layers=m_document->layers;auto artboards=m_document->artboards;auto notes=m_document->notes;
    auto countGroups=m_document->countGroups;
    for (auto &note:notes) {
        note.x-=x;note.y-=y;
        if (!std::isfinite(note.x) || !std::isfinite(note.y))
            return reject(DocumentEditCode::InvalidArgument,"notes","reframed note position is out of range");
    }
    for (auto &group:countGroups) for (auto &marker:group.markers) {
        marker.x-=x;marker.y-=y;
        if (!std::isfinite(marker.x) || !std::isfinite(marker.y))
            return reject(DocumentEditCode::InvalidArgument,"countGroups","reframed count position is out of range");
    }
    for(auto& artboard:artboards) {
        const auto nx=std::int64_t(artboard.region.origin.x)-x,ny=std::int64_t(artboard.region.origin.y)-y;
        if(nx<std::numeric_limits<std::int32_t>::min() || nx>std::numeric_limits<std::int32_t>::max() ||
           ny<std::numeric_limits<std::int32_t>::min() || ny>std::numeric_limits<std::int32_t>::max())
            return reject(DocumentEditCode::InvalidArgument,"artboards","reframed artboard origin is out of range");
        artboard.region.origin={static_cast<std::int32_t>(nx),static_cast<std::int32_t>(ny)};
        if (artboard.geometry) {
            artboard.geometry->transform.translationX-=x;
            artboard.geometry->transform.translationY-=y;
        }
    }
    for(auto& layer:layers) {
        auto& properties=layerProperties(layer);
        if(properties.artboardId) continue; // The artboard origin carries the world translation.
        properties.transform.translationX-=x;properties.transform.translationY-=y;
        const auto shift=[&](LayerMask& mask) {if(!mask.linkedToLayer) {mask.transform.translationX-=x;mask.transform.translationY-=y;}};
        if(properties.appearance.rasterMask)shift(*properties.appearance.rasterMask);
        if(properties.appearance.vectorMask)shift(*properties.appearance.vectorMask);
        if(properties.appearance.filterMask)shift(*properties.appearance.filterMask);
        for(auto& entry:properties.appearance.maskStack)shift(entry.mask);
    }
    const auto oldExtent=m_document->extent;
    m_document->layers.swap(layers);m_document->artboards.swap(artboards);m_document->notes.swap(notes);
    m_document->countGroups.swap(countGroups);
    m_document->extent=region.extent;
    try {
        if(const auto issue=firstValidationIssue(*m_document)) {
            m_document->extent=oldExtent;m_document->layers.swap(layers);m_document->artboards.swap(artboards);m_document->notes.swap(notes);m_document->countGroups.swap(countGroups);
            return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
        }
    } catch(...) {
        m_document->extent=oldExtent;m_document->layers.swap(layers);m_document->artboards.swap(artboards);m_document->notes.swap(notes);m_document->countGroups.swap(countGroups);throw;
    }
    return applied();
}

DocumentEditResult DocumentEditor::ensureInfiniteCanvasRegion(CanvasRegion region)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.ensureInfiniteCanvasRegion(region);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (m_document->canvasMode != CanvasMode::Infinite) {
        return reject(DocumentEditCode::InvalidArgument, "canvasMode",
                      "canvas region growth requires an infinite canvas");
    }
    if (region.extent.width <= 0 || region.extent.height <= 0) {
        return reject(DocumentEditCode::InvalidArgument, "region.extent",
                      "requested canvas region must have a positive extent");
    }

    const auto next = detail::expandedCanvasRegion(canvasRegion(*m_document), region,
                                                    m_document->infiniteCanvas.chunkSize);
    if (!next) {
        return reject(DocumentEditCode::InvalidArgument, "region",
                      "requested canvas region exceeds the supported coordinate range");
    }
    if (*next == canvasRegion(*m_document)) {
        return unchanged();
    }

    const InfiniteCanvas priorCanvas = m_document->infiniteCanvas;
    const CanvasExtent priorExtent = m_document->extent;
    m_document->infiniteCanvas.origin = next->origin;
    m_document->extent = next->extent;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->infiniteCanvas = priorCanvas;
        m_document->extent = priorExtent;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setFrameRate(FrameRate frameRate)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setFrameRate(frameRate);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (m_document->timeline.frameRate.numerator == frameRate.numerator
        && m_document->timeline.frameRate.denominator == frameRate.denominator) {
        return unchanged();
    }

    const FrameRate prior = m_document->timeline.frameRate;
    m_document->timeline.frameRate = frameRate;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->timeline.frameRate = prior;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setFrameCount(FrameIndex frameCount)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setFrameCount(frameCount);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (m_document->timeline.frameCount == frameCount) {
        return unchanged();
    }

    const FrameIndex prior = m_document->timeline.frameCount;
    m_document->timeline.frameCount = frameCount;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->timeline.frameCount = prior;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setStableDiffusionMetadata(
    StableDiffusionMetadata metadata)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setStableDiffusionMetadata(std::move(metadata));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (m_document->stableDiffusionMetadata
        && *m_document->stableDiffusionMetadata == metadata) {
        return unchanged();
    }

    const FormatVersion priorVersion = m_document->formatVersion;
    std::optional<StableDiffusionMetadata> prior =
        std::move(m_document->stableDiffusionMetadata);
    m_document->formatVersion.major = CurrentFormatMajor;
    m_document->formatVersion.minor = std::max<std::uint16_t>(
        m_document->formatVersion.minor, 2);
    m_document->stableDiffusionMetadata = std::move(metadata);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->formatVersion = priorVersion;
        m_document->stableDiffusionMetadata = std::move(prior);
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::clearStableDiffusionMetadata()
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.clearStableDiffusionMetadata();
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (!m_document->stableDiffusionMetadata) {
        return unchanged();
    }

    std::optional<StableDiffusionMetadata> prior =
        std::move(m_document->stableDiffusionMetadata);
    m_document->stableDiffusionMetadata.reset();
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->stableDiffusionMetadata = std::move(prior);
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setPublicationMetadata(PublicationMetadata metadata)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.setPublicationMetadata(std::move(metadata)); });
    if (!requireValidDocument()) return m_lastResult;
    if (m_document->publicationMetadata == metadata) return unchanged();
    const auto version = m_document->formatVersion;
    auto prior = std::move(m_document->publicationMetadata);
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->publicationMetadata = std::move(metadata);
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->formatVersion = version;
        m_document->publicationMetadata = std::move(prior);
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::clearPublicationMetadata()
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.clearPublicationMetadata(); });
    if (!requireValidDocument()) return m_lastResult;
    if (!m_document->publicationMetadata) return unchanged();
    m_document->publicationMetadata.reset();
    return applied();
}

DocumentEditResult DocumentEditor::setDocumentNotes(std::vector<DocumentNote> notes)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.setDocumentNotes(std::move(notes)); });
    if (!requireValidDocument()) return m_lastResult;
    if (m_document->notes==notes) return unchanged();
    const auto version=m_document->formatVersion;
    auto author=m_document->authorship;
    using std::swap;swap(m_document->notes,notes);
    struct Guard {
        Document &document;std::vector<DocumentNote> &prior;DocumentAuthorship &author;
        FormatVersion version;bool published=false;
        ~Guard() noexcept {if (!published) {using std::swap;swap(document.notes,prior);
            swap(document.authorship,author);document.formatVersion=version;}}
    } guard{*m_document,notes,author,version};
    m_document->formatVersion.minor=CurrentFormatMinor;
    if (const auto issue=firstValidationIssue(*m_document))
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    auto result=applied();guard.published=true;return result;
}

DocumentEditResult DocumentEditor::setDocumentCountGroups(std::vector<DocumentCountGroup> groups)
{
    if (m_file) return editFile([&](DocumentEditor &editor) {return editor.setDocumentCountGroups(std::move(groups));});
    if (!requireValidDocument()) return m_lastResult;
    if (m_document->countGroups==groups) return unchanged();
    const auto version=m_document->formatVersion;auto author=m_document->authorship;
    using std::swap;swap(m_document->countGroups,groups);
    struct Guard {
        Document &document;std::vector<DocumentCountGroup> &prior;DocumentAuthorship &author;
        FormatVersion version;bool published=false;
        ~Guard() noexcept {if (!published) {using std::swap;swap(document.countGroups,prior);
            swap(document.authorship,author);document.formatVersion=version;}}
    } guard{*m_document,groups,author,version};
    m_document->formatVersion.minor=CurrentFormatMinor;
    if (const auto issue=firstValidationIssue(*m_document))
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    auto result=applied();guard.published=true;return result;
}

DocumentEditResult DocumentEditor::setSelectionLayerRelations(SelectionLayerRelations next)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.setSelectionLayerRelations(std::move(next)); });
    if (!requireValidDocument()) return m_lastResult;
    const auto &prior=m_document->relations;
    if (prior==next) return unchanged();
    // The graph stores canonical sorted edges. Index only endpoints whose
    // edges changed, once, so lock checks do not rescan the graph for every
    // locked layer and ancestor group.
    std::unordered_set<std::string_view> changedLinkNodes;
    const auto &oldEdges=prior.links.edges(), &newEdges=next.links.edges();
    const auto less=[](const LayerLink &a,const LayerLink &b) {
        return a.first<b.first || (a.first==b.first && a.second<b.second);
    };
    std::size_t oldIndex=0,newIndex=0;
    while (oldIndex<oldEdges.size() || newIndex<newEdges.size()) {
        const LayerLink *changed=nullptr;
        if (newIndex==newEdges.size() || (oldIndex<oldEdges.size() && less(oldEdges[oldIndex],newEdges[newIndex])))
            changed=&oldEdges[oldIndex++];
        else if (oldIndex==oldEdges.size() || less(newEdges[newIndex],oldEdges[oldIndex]))
            changed=&newEdges[newIndex++];
        else {++oldIndex;++newIndex;continue;}
        changedLinkNodes.insert(changed->first);changedLinkNodes.insert(changed->second);
    }
    // A structural lock protects the whole path and its incident graph edges.
    // Lock changes themselves remain editable so the user can always unlock.
    for (const auto &layer:m_document->layers) {
        const auto &id=layerProperties(layer).id;
        if (!hasLayerLock(prior.locks.effective(*m_document,id),LayerLock::Structure)) continue;
        auto oldGroup=prior.groups.groupOf(id), newGroup=next.groups.groupOf(id);
        if (oldGroup!=newGroup) return reject(DocumentEditCode::LayerLocked,"relations.groups","layer structure is locked");
        while (!oldGroup.empty()) {
            const auto *oldValue=prior.groups.find(oldGroup), *newValue=next.groups.find(newGroup);
            if (!oldValue || !newValue || *oldValue!=*newValue)
                return reject(DocumentEditCode::LayerLocked,"relations.groups","ancestor group is locked");
            if (changedLinkNodes.contains(oldGroup))
                return reject(DocumentEditCode::LayerLocked,"relations.links","ancestor group contains a structurally locked layer");
            oldGroup=oldValue->parentId; newGroup=newValue->parentId;
        }
        if (changedLinkNodes.contains(id))
            return reject(DocumentEditCode::LayerLocked,"relations.links","layer structure is locked");
    }
    for (const auto &entry:prior.locks.groups()) {
        if (!hasLayerLock(entry.flags,LayerLock::Structure)) continue;
        const auto *oldGroup=prior.groups.find(entry.id), *newGroup=next.groups.find(entry.id);
        if (!oldGroup || !newGroup || *oldGroup!=*newGroup)
            return reject(DocumentEditCode::LayerLocked,"relations.groups","group structure is locked");
        for (const auto id:changedLinkNodes)
            if (prior.groups.find(id) && prior.groups.descendsFrom(id,entry.id))
                return reject(DocumentEditCode::LayerLocked,"relations.links","group structure is locked");
    }
    const auto version=m_document->formatVersion;
    auto previous=std::move(m_document->relations);
    m_document->relations=std::move(next);
    m_document->formatVersion={CurrentFormatMajor,CurrentFormatMinor};
    if (const auto issue=firstValidationIssue(*m_document)) {
        m_document->relations=std::move(previous); m_document->formatVersion=version;
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertRasterAsset(std::string id,
                                                     RasterLayer pixels,
                                                     std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertRasterAsset(std::move(id), std::move(pixels), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id",
                      "asset id must not be empty");
    }
    if (findAsset(*m_document, id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id",
                      "asset id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets",
                      "asset insertion index is outside the collection");
    }

    m_document->assets.insert(
        m_document->assets.begin() + static_cast<std::ptrdiff_t>(position),
        RasterAsset{std::move(id), std::move(pixels)});
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(
            m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertTextRasterAsset(std::string id,RasterLayer preview,
                                                         TextRasterSource source,std::size_t index)
{
    if (m_file) return editFile([&](DocumentEditor& editor) {
        return editor.insertTextRasterAsset(std::move(id),std::move(preview),std::move(source),index);
    });
    if (!requireValidDocument()) return m_lastResult;
    if (id.empty()) return reject(DocumentEditCode::InvalidArgument,"asset.id","asset id must not be empty");
    if (findAsset(*m_document,id) || findAudioAsset(*m_document,id))
        return reject(DocumentEditCode::DuplicateAssetId,"asset.id","asset id already exists");
    const auto position=insertionIndex(index,m_document->assets.size());
    if (position>m_document->assets.size())
        return reject(DocumentEditCode::IndexOutOfRange,"assets","asset insertion index is outside the collection");
    RasterAsset value{std::move(id),std::move(preview)};
    value.textSource=std::make_shared<const TextRasterSource>(std::move(source));
    const auto prior=m_document->formatVersion;
    m_document->assets.insert(m_document->assets.begin()+static_cast<std::ptrdiff_t>(position),std::move(value));
    m_document->formatVersion={CurrentFormatMajor,CurrentFormatMinor};
    try {
        if (const auto issue=firstValidationIssue(*m_document)) {
            m_document->assets.erase(m_document->assets.begin()+static_cast<std::ptrdiff_t>(position));
            m_document->formatVersion=prior;
            return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
        }
    } catch (...) {
        m_document->assets.erase(m_document->assets.begin()+static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion=prior;throw;
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertMlsdAsset(MlsdAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertMlsdAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceMlsdAsset(const std::string &id, MlsdAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceMlsdAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findMlsdAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "mlsd asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the mlsd asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->segments == asset.segments) { return unchanged(); }
    MlsdAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertLinkedCanvasAsset(LinkedCanvasAsset asset, std::size_t index)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.insertLinkedCanvasAsset(std::move(asset), index); });
    if (!requireValidDocument()) return m_lastResult;
    if (asset.id.empty()) return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty");
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id))
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    if (!validLinkedCanvas(asset))
        return reject(DocumentEditCode::InvalidArgument, "asset.document", "invalid embedded document or frame");
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size())
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    const auto priorVersion = m_document->formatVersion;
    auto priorAuthorship = m_document->authorship;
    auto priorResult = m_lastResult;
    const auto priorRevision = m_revision;
    bool inserted = false;
    bool active = true;
    const auto rollback = [&] {
        if (inserted) m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        using std::swap; swap(m_document->authorship, priorAuthorship);
        m_revision = priorRevision; m_lastResult = std::move(priorResult);
    };
    try {
        m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
        m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
        inserted = true;
        if (const auto issue = firstValidationIssue(*m_document)) {
            rollback(); active = false;
            return reject(codeForValidationIssue(*issue), issue->path, issue->message);
        }
        return applied();
    } catch (...) {
        if (active) rollback();
        throw;
    }
}

DocumentEditResult DocumentEditor::replaceLinkedCanvasAsset(const std::string &id, LinkedCanvasAsset asset)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.replaceLinkedCanvasAsset(id, std::move(asset)); });
    if (!requireValidDocument()) return m_lastResult;
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *existing = findAsset(*m_document, id);
    auto *target = existing ? std::get_if<LinkedCanvasAsset>(existing) : nullptr;
    if (!target) return reject(existing ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                               "assets", "linked canvas asset was not found");
    if (asset.id != id) return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the asset id");
    if (!validLinkedCanvas(asset))
        return reject(DocumentEditCode::InvalidArgument, "asset.document", "invalid embedded document or frame");
    if (*target == asset) return unchanged();
    auto priorAuthorship = m_document->authorship;
    auto priorResult = m_lastResult;
    const auto priorVersion = m_document->formatVersion;
    const auto priorRevision = m_revision;
    auto prior = std::move(*target);
    *target = std::move(asset);
    bool changed = true;
    const auto rollback = [&] {
        *target = std::move(prior);
        using std::swap; swap(m_document->authorship, priorAuthorship);
        m_document->formatVersion = priorVersion;
        m_revision = priorRevision; m_lastResult = std::move(priorResult);
    };
    try {
        if (const auto issue = firstValidationIssue(*m_document)) {
            rollback(); changed = false;
            return reject(codeForValidationIssue(*issue), issue->path, issue->message);
        }
        return applied();
    } catch (...) {
        if (changed) rollback();
        throw;
    }
}

DocumentEditResult DocumentEditor::insertCannyAsset(CannyAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertCannyAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceCannyAsset(const std::string &id, CannyAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceCannyAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findCannyAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "canny asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the canny asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->mask == asset.mask) { return unchanged(); }
    CannyAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertScribbleAsset(ScribbleAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertScribbleAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceScribbleAsset(const std::string &id, ScribbleAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceScribbleAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findScribbleAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "scribble asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the scribble asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->mask == asset.mask) { return unchanged(); }
    ScribbleAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertLineArtAsset(LineArtAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertLineArtAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceLineArtAsset(const std::string &id, LineArtAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceLineArtAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findLineArtAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "lineArt asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the lineArt asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->coverage == asset.coverage) { return unchanged(); }
    LineArtAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertNormalMapAsset(NormalMapAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertNormalMapAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceNormalMapAsset(const std::string &id, NormalMapAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceNormalMapAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findNormalMapAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "normalMap asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the normalMap asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->samples == asset.samples) { return unchanged(); }
    NormalMapAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertShuffleAsset(ShuffleAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertShuffleAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceShuffleAsset(const std::string &id, ShuffleAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceShuffleAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findShuffleAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "shuffle asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the shuffle asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->colors == asset.colors) { return unchanged(); }
    ShuffleAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertTileAsset(TileAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertTileAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceTileAsset(const std::string &id, TileAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceTileAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findTileAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "tile asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the tile asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->colors == asset.colors) { return unchanged(); }
    TileAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertReferenceAsset(ReferenceAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertReferenceAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceReferenceAsset(const std::string &id, ReferenceAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceReferenceAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findReferenceAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "reference asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the reference asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->colors == asset.colors) { return unchanged(); }
    ReferenceAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertIpAdapterAsset(IpAdapterAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertIpAdapterAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceIpAdapterAsset(const std::string &id, IpAdapterAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceIpAdapterAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findIpAdapterAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "ipAdapter asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the ipAdapter asset id");
    }
    if (*target == asset) { return unchanged(); }
    IpAdapterAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertDepthAsset(DepthAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertDepthAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceDepthAsset(const std::string &id, DepthAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceDepthAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findDepthAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "depth asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the depth asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->values == asset.values) { return unchanged(); }
    DepthAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertPoseAsset(PoseAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertPoseAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replacePoseAsset(const std::string &id, PoseAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replacePoseAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findPoseAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "pose asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the pose asset id");
    }
    if (target->viewport.width == asset.viewport.width && target->viewport.height == asset.viewport.height
        && target->people == asset.people) { return unchanged(); }
    PoseAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertChunkedRasterAsset(ChunkedRasterAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertChunkedRasterAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertVideoAsset(VideoAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertVideoAsset(std::move(asset), index); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    if (asset.id.empty()) { return reject(DocumentEditCode::InvalidArgument, "asset.id", "asset id must not be empty"); }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id", "asset id already exists");
    }
    const auto position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets", "asset insertion index is outside the collection");
    }
    const auto priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->assets.insert(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceVideoAsset(const std::string &id, VideoAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceVideoAsset(id, std::move(asset)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    auto *target = findVideoAsset(*m_document, id);
    if (!target) {
        return reject(findAsset(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::AssetNotFound,
                      "assets", "video asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id", "replacement must preserve the video asset id");
    }
    if (target->frameRate.numerator == asset.frameRate.numerator && target->frameRate.denominator == asset.frameRate.denominator
        && target->frames.size() == asset.frames.size()
        && std::equal(target->frames.begin(), target->frames.end(), asset.frames.begin(), sameRaster)) { return unchanged(); }
    VideoAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setVideoPlayback(const std::string &id, VideoPlayback playback)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.setVideoPlayback(id, playback); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *target = findVideoLayer(*m_document, id);
    if (!target) {
        return reject(findLayer(*m_document, id) ? DocumentEditCode::AssetKindMismatch : DocumentEditCode::LayerNotFound,
                      "layers", "video layer was not found");
    }
    if (target->playback == playback) { return unchanged(); }
    auto replacement = *target;
    replacement.playback = playback;
    return replaceLayer(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::setLayerMotion(const std::string &id, std::vector<MotionKeyframe> keyframes)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.setLayerMotion(id, std::move(keyframes)); });
    }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *target = findLayer(*m_document, id);
    if (!target) { return reject(DocumentEditCode::LayerNotFound, "layers", "layer was not found"); }
    if (layerProperties(*target).motion == keyframes) { return unchanged(); }
    auto replacement = *target;
    layerProperties(replacement).motion = std::move(keyframes);
    return replaceLayer(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::insertVectorAsset(std::string id,
                                                     CanvasExtent viewport,
                                                     std::vector<VectorPath> paths,
                                                     std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertVectorAsset(std::move(id), viewport, std::move(paths), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id",
                      "asset id must not be empty");
    }
    if (findAsset(*m_document, id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id",
                      "asset id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->assets.size());
    if (position > m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets",
                      "asset insertion index is outside the collection");
    }

    m_document->assets.insert(
        m_document->assets.begin() + static_cast<std::ptrdiff_t>(position),
        VectorAsset{std::move(id), viewport, std::move(paths)});
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->assets.erase(
            m_document->assets.begin() + static_cast<std::ptrdiff_t>(position));
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceColorRasters(std::optional<DocumentColorEncoding> encoding,
                                                       std::vector<RasterAsset> rasters,
                                                       std::uint64_t expectedRevision)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceColorRasters(std::move(encoding),std::move(rasters),expectedRevision);
        });
    }
    if (!requireValidDocument()) return m_lastResult;
    if (m_document->authorship.revision()!=expectedRevision)
        return reject(DocumentEditCode::InvalidArgument,"authorship.revision","the color conversion source is stale");

    const bool encodingChanged=m_document->colorEncoding!=encoding;
    std::unordered_set<std::string> ids;
    ids.reserve(rasters.size());
    bool changed=encodingChanged;
    for (const auto &replacement:rasters) {
        if (!ids.insert(replacement.id).second)
            return reject(DocumentEditCode::DuplicateAssetId,"assets","a color raster was supplied twice");
        const auto *old=findRasterAsset(*m_document,replacement.id);
        if (!old) return reject(DocumentEditCode::AssetNotFound,"assets","color raster was not found");
        const bool sameScene=old->scene3D==replacement.scene3D ||
            (old->scene3D && replacement.scene3D && *old->scene3D==*replacement.scene3D);
        const bool sameMask=old->nativeMask==replacement.nativeMask ||
            (old->nativeMask && replacement.nativeMask && *old->nativeMask==*replacement.nativeMask);
        const bool sameText=old->textSource==replacement.textSource ||
            (old->textSource && replacement.textSource && *old->textSource==*replacement.textSource);
        if (!sameScene || !sameMask || !sameText || old->pixels.width!=replacement.pixels.width || old->pixels.height!=replacement.pixels.height)
            return reject(DocumentEditCode::InvalidArgument,"assets","color conversion cannot change geometry or retained source ownership");
        const bool sameNative=old->nativeColor==replacement.nativeColor ||
            (old->nativeColor && replacement.nativeColor && *old->nativeColor==*replacement.nativeColor);
        const bool samePixels=sameRaster(old->pixels,replacement.pixels);
        if (sameNative && samePixels) continue;
        changed=true;
        const auto locks=m_document->relations.locks.assetLocks(*m_document,replacement.id);
        if (hasLayerLock(locks,LayerLock::Pixels))
            return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer has locked pixels");
        if (hasLayerLock(locks,LayerLock::Transparency)) {
            if (old->pixels.pixels.size()!=replacement.pixels.pixels.size())
                return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer has locked transparency");
            for (std::size_t i=0;i<old->pixels.pixels.size();++i) {
                const auto before=nativeAlpha(*old,m_document->colorEncoding,i);
                const auto after=nativeAlpha(replacement,encoding,i);
                if (!before || !after || *before!=*after)
                    return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer has locked transparency");
            }
        }
    }
    if (encodingChanged) for (const auto &asset:m_document->assets) {
        const auto *raster=std::get_if<RasterAsset>(&asset);
        if (raster && raster->nativeColor && !ids.contains(raster->id))
            return reject(DocumentEditCode::InvalidArgument,"assets.nativeColor",
                          "an encoding change must replace every native raster");
    }
    if (!changed) return unchanged();

    // All allocations and identity checks happen before the first swap. The
    // guard owns the former values and restores them if validation, authorship
    // recording or the file transaction fails; no partial color set escapes.
    struct Guard {
        Document &document;
        std::optional<DocumentColorEncoding> &encoding;
        std::vector<RasterAsset> &saved;
        DocumentAuthorship author;
        FormatVersion version;
        bool committed=false;
        ~Guard() noexcept {
            if (committed) return;
            for (auto &value:saved) {
                auto *raster=findRasterAsset(document,value.id);
                if (raster) std::swap(*raster,value);
            }
            using std::swap; swap(document.colorEncoding,encoding);
            swap(document.authorship,author); document.formatVersion=version;
        }
    } guard{*m_document,encoding,rasters,m_document->authorship,m_document->formatVersion};
    for (auto &replacement:rasters) std::swap(*findRasterAsset(*m_document,replacement.id),replacement);
    std::swap(m_document->colorEncoding,encoding);
    m_document->formatVersion={CurrentFormatMajor,CurrentFormatMinor};
    if (const auto issue=firstValidationIssue(*m_document))
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    auto result=applied(); guard.committed=true; return result;
}

DocumentEditResult DocumentEditor::replaceRasterPixels(const std::string &id,
                                                       RasterLayer pixels)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceRasterPixels(id, std::move(pixels));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *raster = std::get_if<RasterAsset>(asset);
    if (!raster) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not raster content");
    }
    if (sameRaster(raster->pixels, pixels)) {
        return unchanged();
    }
    if (raster->nativeColor || raster->nativeMask || raster->textSource)
        return reject(DocumentEditCode::InvalidArgument,"assets.nativeColor",
                      "native samples or text sources must be updated together with their preview");
    const auto flags=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(flags,LayerLock::Pixels) ||
        (hasLayerLock(flags,LayerLock::Structure) &&
         (raster->pixels.width!=pixels.width || raster->pixels.height!=pixels.height)))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer is locked");
    if (hasLayerLock(flags,LayerLock::Transparency)) {
        if (raster->pixels.width!=pixels.width || raster->pixels.height!=pixels.height ||
            raster->pixels.pixels.size()!=pixels.pixels.size() ||
            !std::equal(raster->pixels.pixels.begin(),raster->pixels.pixels.end(),pixels.pixels.begin(),
                        [](auto a,auto b){return (a>>24)==(b>>24);}))
            return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer has locked transparency");
    }

    RasterLayer prior = std::move(raster->pixels);
    raster->pixels = std::move(pixels);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        raster->pixels = std::move(prior);
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceVectorData(const std::string &id,
                                                     CanvasExtent viewport,
                                                     std::vector<VectorPath> paths)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceVectorData(id, viewport, std::move(paths));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *vector = std::get_if<VectorAsset>(asset);
    if (!vector) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not vector content");
    }

    const auto flags=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(flags,LayerLock::Pixels) || hasLayerLock(flags,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects its content or transparency");

    const CanvasExtent priorViewport = vector->viewport;
    std::vector<VectorPath> priorPaths = std::move(vector->paths);
    vector->viewport = viewport;
    vector->paths = std::move(paths);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        vector->viewport = priorViewport;
        vector->paths = std::move(priorPaths);
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceProceduralContent(Asset content)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.replaceProceduralContent(std::move(content)); });
    if (!requireValidDocument()) return m_lastResult;
    if (!std::holds_alternative<FillLayerContent>(content) && !std::holds_alternative<AdjustmentLayerContent>(content))
        return reject(DocumentEditCode::InvalidArgument,"assets","content must be a fill or adjustment");
    const std::string id=assetId(content);
    auto *target=findAsset(*m_document,id);
    if (!target) return reject(DocumentEditCode::AssetNotFound,"assets","content asset was not found");
    if (target->index()!=content.index()) return reject(DocumentEditCode::AssetKindMismatch,"assets","content kind cannot change");
    const bool same=std::holds_alternative<FillLayerContent>(content)
        ? std::get<FillLayerContent>(*target)==std::get<FillLayerContent>(content)
        : std::get<AdjustmentLayerContent>(*target)==std::get<AdjustmentLayerContent>(content);
    if (same) return unchanged();
    const auto locks=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(locks,LayerLock::Pixels) || hasLayerLock(locks,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects its content");
    const auto version=m_document->formatVersion;
    auto authorship=m_document->authorship;
    auto lastResult=m_lastResult;
    const auto revision=m_revision;
    using std::swap; swap(*target,content);
    bool candidateInstalled=true;
    try {
        m_document->formatVersion={CurrentFormatMajor,CurrentFormatMinor};
        if (const auto issue=firstValidationIssue(*m_document)) {
            swap(*target,content); candidateInstalled=false; m_document->formatVersion=version;
            return reject(codeForValidationIssue(*issue),issue->path,issue->message);
        }
        return applied();
    } catch (...) {
        if (candidateInstalled) swap(*target,content);
        swap(m_document->authorship,authorship);
        m_document->formatVersion=version; m_lastResult=std::move(lastResult); m_revision=revision;
        throw;
    }
}

DocumentEditResult DocumentEditor::renameAsset(const std::string &id,
                                               std::string replacementId)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.renameAsset(id, std::move(replacementId));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    if (id == replacementId) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.assetLocks(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"assets.id","a referencing layer has locked structure");
    if (replacementId.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "asset.id",
                      "replacement asset id must not be empty");
    }
    if (findAsset(*m_document, replacementId)) {
        return reject(DocumentEditCode::DuplicateAssetId, "asset.id",
                      "replacement asset id already exists");
    }

    // Prepare every replacement string before touching the owner. Swaps are
    // nonthrowing, so failures in validation, error reporting or authorship
    // can restore the asset ID and all direct/indirect references exactly.
    std::vector<std::pair<std::string *,std::string>> changes;
    const auto add=[&](std::string &value) {
        if (value==id) changes.emplace_back(&value,replacementId);
    };
    add(std::visit([](auto &value)->std::string & { return value.id; },*asset));
    for (auto &item:m_document->assets)
        if (auto *fill=std::get_if<FillLayerContent>(&item)) add(fill->patternAssetId);
    for (auto &layer:m_document->layers) {
        auto &appearance=layerProperties(layer).appearance;
        for (auto *mask:{&appearance.rasterMask,&appearance.vectorMask,&appearance.filterMask})
            if (*mask) add((*mask)->assetId);
        for (auto &entry:appearance.maskStack) add(entry.mask.assetId);
        if (auto *source=staticLayerSource(layer)) add(source->assetId);
    }
    for (auto &frame:m_document->frames) for (auto &key:frame.keyframes) add(key.assetId);
    auto authorship=m_document->authorship;
    auto lastResult=m_lastResult;
    const auto revision=m_revision;
    const auto version=m_document->formatVersion;
    for (auto &[slot,value]:changes) slot->swap(value);
    bool candidateInstalled=true;
    const auto restore=[&] {
        for (auto &[slot,value]:changes) slot->swap(value);
        candidateInstalled=false;
    };
    try {
        if (const auto issue=firstValidationIssue(*m_document)) {
            restore();
            return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
        }
        return applied();
    } catch (...) {
        if (candidateInstalled) restore();
        using std::swap; swap(m_document->authorship,authorship);
        m_document->formatVersion=version; m_lastResult=std::move(lastResult); m_revision=revision;
        throw;
    }
}

DocumentEditResult DocumentEditor::moveAsset(const std::string &id,
                                             std::size_t destinationIndex)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.moveAsset(id, destinationIndex);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::optional<std::size_t> sourceIndex = assetIndex(*m_document, id);
    if (!sourceIndex) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    if (destinationIndex >= m_document->assets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "assets",
                      "asset destination index is outside the collection");
    }
    if (*sourceIndex == destinationIndex) {
        return unchanged();
    }
    moveElement(m_document->assets, *sourceIndex, destinationIndex);
    return applied();
}

DocumentEditResult DocumentEditor::removeAsset(const std::string &id)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.removeAsset(id);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::optional<std::size_t> position = assetIndex(*m_document, id);
    if (!position) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    if (!assetReferences(*m_document, id).empty()) {
        return reject(DocumentEditCode::AssetReferenced, "assets",
                      "asset is still referenced by one or more layers");
    }

    Asset removed = std::move(m_document->assets[*position]);
    m_document->assets.erase(
        m_document->assets.begin() + static_cast<std::ptrdiff_t>(*position));
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->assets.insert(
            m_document->assets.begin() + static_cast<std::ptrdiff_t>(*position),
            std::move(removed));
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertAudioAsset(AudioAsset asset, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertAudioAsset(std::move(asset), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (asset.id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "audioAsset.id", "audio asset id must not be empty");
    }
    if (findAsset(*m_document, asset.id) || findAudioAsset(*m_document, asset.id)) {
        return reject(DocumentEditCode::DuplicateAssetId, "audioAsset.id", "asset id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->audioAssets.size());
    if (position > m_document->audioAssets.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "audioAssets", "audio asset insertion index is outside the collection");
    }
    const FormatVersion priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->audioAssets.insert(m_document->audioAssets.begin()
        + static_cast<std::ptrdiff_t>(position), std::move(asset));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->audioAssets.erase(m_document->audioAssets.begin()
            + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceAudioAsset(const std::string &id, AudioAsset asset)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceAudioAsset(id, std::move(asset));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    AudioAsset *target = findAudioAsset(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::AssetNotFound, "audioAssets", "audio asset was not found");
    }
    if (asset.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "audioAsset.id", "replacement must preserve the audio asset id");
    }
    if (*target == asset) {
        return unchanged();
    }
    AudioAsset prior = std::move(*target);
    *target = std::move(asset);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::removeAudioAsset(const std::string &id)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.removeAudioAsset(id); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    AudioAsset *target = findAudioAsset(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::AssetNotFound, "audioAssets", "audio asset was not found");
    }
    for (const AudioTrackLayer &track : m_document->audioTracks) {
        if (std::any_of(track.clips.begin(), track.clips.end(),
                        [&id](const AudioClip &clip) { return clip.assetId == id; })) {
            return reject(DocumentEditCode::AssetReferenced, "audioAssets", "audio asset is referenced by a clip");
        }
    }
    m_document->audioAssets.erase(m_document->audioAssets.begin()
        + (target - m_document->audioAssets.data()));
    return applied();
}

DocumentEditResult DocumentEditor::insertAudioTrack(AudioTrackLayer track, std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertAudioTrack(std::move(track), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (track.id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "audioTrack.id", "audio track id must not be empty");
    }
    if (findLayer(*m_document, track.id) || findAudioTrack(*m_document, track.id)) {
        return reject(DocumentEditCode::DuplicateLayerId, "audioTrack.id", "layer id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->audioTracks.size());
    if (position > m_document->audioTracks.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "audioTracks", "audio track insertion index is outside the collection");
    }
    const FormatVersion priorVersion = m_document->formatVersion;
    m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    m_document->audioTracks.insert(m_document->audioTracks.begin()
        + static_cast<std::ptrdiff_t>(position), std::move(track));
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->audioTracks.erase(m_document->audioTracks.begin()
            + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceAudioTrack(const std::string &id, AudioTrackLayer track)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceAudioTrack(id, std::move(track));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    if (track.id != id) {
        return reject(DocumentEditCode::InvalidArgument, "audioTrack.id", "replacement must preserve the audio track id");
    }
    if (*target == track) {
        return unchanged();
    }
    AudioTrackLayer prior = std::move(*target);
    *target = std::move(track);
    if (const auto issue = firstValidationIssue(*m_document)) {
        *target = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::moveAudioTrack(const std::string &id, std::size_t destinationIndex)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.moveAudioTrack(id, destinationIndex); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    if (destinationIndex >= m_document->audioTracks.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "audioTracks", "audio track destination is outside the collection");
    }
    const auto sourceIndex = static_cast<std::size_t>(target - m_document->audioTracks.data());
    if (sourceIndex == destinationIndex) {
        return unchanged();
    }
    moveElement(m_document->audioTracks, sourceIndex, destinationIndex);
    return applied();
}

DocumentEditResult DocumentEditor::removeAudioTrack(const std::string &id)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.removeAudioTrack(id); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    m_document->audioTracks.erase(m_document->audioTracks.begin()
        + (target - m_document->audioTracks.data()));
    return applied();
}

DocumentEditResult DocumentEditor::insertAudioClip(const std::string &id, AudioClip clip)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.insertAudioClip(id, std::move(clip)); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    AudioTrackLayer replacement = *target;
    replacement.clips.push_back(std::move(clip));
    std::stable_sort(replacement.clips.begin(), replacement.clips.end(),
        [](const AudioClip &a, const AudioClip &b) { return a.startFrame < b.startFrame; });
    return replaceAudioTrack(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::replaceAudioClip(const std::string &id,
                                                   const std::string &clipId, AudioClip clip)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.replaceAudioClip(id, clipId, std::move(clip)); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    if (!findAudioClip(*target, clipId)) {
        return reject(DocumentEditCode::AudioClipNotFound, "audioTrack.clips", "audio clip was not found");
    }
    if (clip.id != clipId) {
        return reject(DocumentEditCode::InvalidArgument, "audioClip.id", "replacement must preserve the audio clip id");
    }
    AudioTrackLayer replacement = *target;
    *findAudioClip(replacement, clipId) = std::move(clip);
    std::stable_sort(replacement.clips.begin(), replacement.clips.end(),
        [](const AudioClip &a, const AudioClip &b) { return a.startFrame < b.startFrame; });
    return replaceAudioTrack(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::removeAudioClip(const std::string &id, const std::string &clipId)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) { return editor.removeAudioClip(id, clipId); });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const AudioTrackLayer *target = findAudioTrack(*m_document, id);
    if (!target) {
        return reject(DocumentEditCode::LayerNotFound, "audioTracks", "audio track was not found");
    }
    if (!findAudioClip(*target, clipId)) {
        return reject(DocumentEditCode::AudioClipNotFound, "audioTrack.clips", "audio clip was not found");
    }
    AudioTrackLayer replacement = *target;
    std::erase_if(replacement.clips, [&clipId](const AudioClip &clip) { return clip.id == clipId; });
    return replaceAudioTrack(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::insertMlsdLayer(MlsdLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static mlsd layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertCannyLayer(CannyLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static canny layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertScribbleLayer(ScribbleLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static scribble layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertLineArtLayer(LineArtLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static lineArt layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertNormalMapLayer(NormalMapLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static normalMap layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertShuffleLayer(ShuffleLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static shuffle layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertTileLayer(TileLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static tile layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertReferenceLayer(ReferenceLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static reference layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertIpAdapterLayer(IpAdapterLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static ipAdapter layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertDepthLayer(DepthLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static depth layers cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::insertPoseLayer(PoseLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) { return insertKeyframedLayer(std::move(layer), std::move(keyframes), index); }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument,"layer.source","static poses cannot own keyframes"); }
    return insertLayer(std::move(layer),index);
}

DocumentEditResult DocumentEditor::setMlsdSegment(const std::string &id, const std::string &segmentId, MlsdSegment segment)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setMlsdSegment(id,segmentId,std::move(segment)); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findMlsdAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","MLSD asset was not found"); }
    if (segment.id!=segmentId) { return reject(DocumentEditCode::InvalidArgument,"segment.id","replacement must preserve the segment id"); }
    auto replacement=*asset;
    for (auto &target:replacement.segments) {
        if (target.id==segmentId) { target=std::move(segment); return replaceMlsdAsset(id,std::move(replacement)); }
    }
    return reject(DocumentEditCode::InvalidArgument,"segment.id","MLSD segment was not found");
}

DocumentEditResult DocumentEditor::setCannySample(const std::string &id, std::int32_t x, std::int32_t y, std::uint8_t value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setCannySample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findCannyAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","canny asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"canny.sample","sample is outside the canny viewport");
    }
    auto replacement=*asset;
    replacement.mask[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceCannyAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setScribbleSample(const std::string &id, std::int32_t x, std::int32_t y, std::uint8_t value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setScribbleSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findScribbleAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","scribble asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"scribble.sample","sample is outside the scribble viewport");
    }
    auto replacement=*asset;
    replacement.mask[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceScribbleAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setLineArtSample(const std::string &id, std::int32_t x, std::int32_t y, double value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setLineArtSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findLineArtAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","lineArt asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"lineArt.sample","sample is outside the lineArt viewport");
    }
    auto replacement=*asset;
    replacement.coverage[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceLineArtAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setNormalMapSample(const std::string &id, std::int32_t x, std::int32_t y, NormalMapSample value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setNormalMapSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findNormalMapAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","normalMap asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"normalMap.sample","sample is outside the normalMap viewport");
    }
    auto replacement=*asset;
    replacement.samples[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceNormalMapAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setShuffleSample(const std::string &id, std::int32_t x, std::int32_t y, ShuffleColor value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setShuffleSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findShuffleAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","shuffle asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"shuffle.sample","sample is outside the shuffle viewport");
    }
    auto replacement=*asset;
    replacement.colors[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceShuffleAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setTileSample(const std::string &id, std::int32_t x, std::int32_t y, TileColor value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setTileSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findTileAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","tile asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"tile.sample","sample is outside the tile viewport");
    }
    auto replacement=*asset;
    replacement.colors[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceTileAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setReferenceSettings(const std::string &id, ReferenceSettings settings)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setReferenceSettings(id,settings); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *layer=findReferenceLayer(*m_document,id);
    if (!layer) { return reject(DocumentEditCode::LayerNotFound,"layer","reference layer was not found"); }
    if (layer->reference==settings) { return unchanged(); }
    auto replacement=*layer; replacement.reference=settings;
    return replaceLayer(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setReferenceSample(const std::string &id, std::int32_t x, std::int32_t y, ReferenceColor value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setReferenceSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findReferenceAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","reference asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"reference.sample","sample is outside the reference viewport");
    }
    auto replacement=*asset;
    replacement.colors[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceReferenceAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setIpAdapterValue(const std::string &id, IpAdapterBranch branch,
    std::uint32_t token, std::uint32_t channel, float value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setIpAdapterValue(id,branch,token,channel,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findIpAdapterAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","IP-Adapter asset was not found"); }
    if (branch!=IpAdapterBranch::Conditional && branch!=IpAdapterBranch::Unconditional)
        return reject(DocumentEditCode::InvalidArgument,"branch","unknown IP-Adapter branch");
    if (branch==IpAdapterBranch::Unconditional && !asset->unconditional)
        return reject(DocumentEditCode::InvalidArgument,"branch","unconditional embedding is absent");
    const auto &tensor=branch==IpAdapterBranch::Conditional ? asset->conditional : *asset->unconditional;
    if (token>=tensor.tokenCount || channel>=tensor.channelCount)
        return reject(DocumentEditCode::IndexOutOfRange,"tensor","embedding coordinate is out of range");
    auto replacement=*asset;
    auto &target=branch==IpAdapterBranch::Conditional ? replacement.conditional : *replacement.unconditional;
    target.values[std::size_t(token)*target.channelCount+channel]=value;
    return replaceIpAdapterAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setDepthSample(const std::string &id, std::int32_t x, std::int32_t y, double value)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setDepthSample(id,x,y,value); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset=findDepthAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"assets","depth asset was not found"); }
    if (x<0 || y<0 || x>=asset->viewport.width || y>=asset->viewport.height) {
        return reject(DocumentEditCode::IndexOutOfRange,"depth.sample","sample is outside the depth viewport");
    }
    auto replacement=*asset;
    replacement.values[std::size_t(y)*asset->viewport.width+x]=value;
    return replaceDepthAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setPoseAnchor(const std::string &id, const std::string &personId,
    PoseGroup group, std::uint32_t index, PoseAnchor anchor)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setPoseAnchor(id,personId,group,index,anchor); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset = findPoseAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"asset","pose asset was not found"); }
    auto replacement = *asset;
    auto person = std::find_if(replacement.people.begin(),replacement.people.end(),[&](const auto &p) { return p.id == personId; });
    if (person == replacement.people.end()) { return reject(DocumentEditCode::InvalidArgument,"person","pose person was not found"); }
    auto anchors = poseAnchors(*person,group);
    if (index >= anchors.size()) { return reject(DocumentEditCode::IndexOutOfRange,"anchor","pose anchor index is invalid"); }
    const auto &prior = anchors[index];
    if (prior.locked && (prior.x != anchor.x || prior.y != anchor.y || prior.z != anchor.z)) {
        return reject(DocumentEditCode::InvalidArgument,"anchor.locked","unlock the anchor before moving it");
    }
    anchors[index] = anchor; return replacePoseAsset(id,std::move(replacement));
}

DocumentEditResult DocumentEditor::setPoseExpressionWeight(const std::string &id, const std::string &personId,
    const std::string &expressionId, double weight)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setPoseExpressionWeight(id,personId,expressionId,weight); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *asset = findPoseAsset(*m_document,id);
    if (!asset) { return reject(DocumentEditCode::AssetNotFound,"asset","pose asset was not found"); }
    auto replacement = *asset;
    for (auto &person : replacement.people) if (person.id == personId) {
        for (auto &expression : person.expressions) if (expression.id == expressionId) {
            expression.weight = weight; return replacePoseAsset(id,std::move(replacement));
        }
    }
    return reject(DocumentEditCode::InvalidArgument,"expression","pose expression was not found");
}

DocumentEditResult DocumentEditor::insertSemanticSegmentLayer(
    SemanticSegmentLayer layer, std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    if (std::holds_alternative<KeyframedSource>(layer.source)) {
        return insertKeyframedLayer(std::move(layer), std::move(keyframes), index);
    }
    if (!keyframes.empty()) { return reject(DocumentEditCode::InvalidArgument, "layer.source", "static semantic layers cannot own frame placements"); }
    return insertLayer(std::move(layer), index);
}

DocumentEditResult DocumentEditor::setSemanticSegmentation(const std::string &id, SemanticSegmentation segmentation)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setSemanticSegmentation(id, std::move(segmentation)); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    const auto *layer = findSemanticSegmentLayer(*m_document, id);
    if (!layer) { return reject(DocumentEditCode::LayerNotFound, "layer", "semantic layer was not found"); }
    if (layer->segmentation == segmentation) { return unchanged(); }
    auto replacement = *layer; replacement.segmentation = std::move(segmentation);
    return replaceLayer(id, std::move(replacement));
}

ControlNetParametersResult DocumentEditor::controlNetParameters(const std::string &id) const
{
    if (!isBound()) return {{},"no valid document is bound to the editor"};
    return getControlNetParameters(*m_document,id);
}

DocumentEditResult DocumentEditor::patchControlNetSettings(const std::string &id, ControlNetSettingsPatch patch)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.patchControlNetSettings(id,std::move(patch)); });
    if (!requireValidDocument()) return m_lastResult;
    const auto *layer=findLayer(*m_document,id);
    const auto *current=layer ? iiSharedCanvas::controlNetSettings(*layer) : nullptr;
    if (!current) return reject(DocumentEditCode::LayerNotFound,"layer","ControlNet layer was not found");
    auto settings=*current;
    if (patch.enabled) settings.enabled=*patch.enabled;
    if (patch.modelId) settings.modelId=std::move(*patch.modelId);
    if (patch.modelRevision) settings.modelRevision=std::move(*patch.modelRevision);
    if (patch.conditioningScale) settings.conditioningScale=*patch.conditioningScale;
    if (patch.guidanceStart) settings.guidanceStart=*patch.guidanceStart;
    if (patch.guidanceEnd) settings.guidanceEnd=*patch.guidanceEnd;
    return setControlNetSettings(id,std::move(settings));
}

DocumentEditResult DocumentEditor::setControlNetParameters(const std::string &id, ControlNetParameters parameters)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.setControlNetParameters(id,std::move(parameters)); });
    if (!requireValidDocument()) return m_lastResult;
    auto *layer=findLayer(*m_document,id);
    if (!layer || !iiSharedCanvas::controlNetSettings(*layer))
        return reject(DocumentEditCode::LayerNotFound,"layer","ControlNet layer was not found");
    if (parameters.layer.index()!=layer->index() || layerProperties(parameters.layer).id!=id)
        return reject(DocumentEditCode::InvalidArgument,"layer","parameter edits must preserve layer type and id");
    const auto &source=layerSource(*layer); const auto &replacement=layerSource(parameters.layer);
    bool sameSource=source.index()==replacement.index();
    if (sameSource) {
        if (const auto *s=std::get_if<StaticSource>(&source))
            sameSource=s->assetId==std::get<StaticSource>(replacement).assetId;
        else sameSource=std::get<KeyframedSource>(source).frameIndices==std::get<KeyframedSource>(replacement).frameIndices;
    }
    if (!sameSource) return reject(DocumentEditCode::InvalidArgument,"layer.source","parameter edits must preserve source references");
    std::unordered_set<std::string> required;
    if (const auto *s=std::get_if<StaticSource>(&source)) required.insert(s->assetId);
    else for (auto frame:std::get<KeyframedSource>(source).frameIndices) required.insert(findKeyframe(*m_document,id,frame)->assetId);
    if (parameters.assets.size()!=required.size())
        return reject(DocumentEditCode::InvalidArgument,"assets","provide every unique source asset exactly once");
    std::vector<Asset *> targets; targets.reserve(parameters.assets.size());
    for (const auto &asset:parameters.assets) {
        if (!required.erase(assetId(asset)))
            return reject(DocumentEditCode::InvalidArgument,"assets","unknown or duplicate source asset id");
        auto *target=findAsset(*m_document,assetId(asset));
        if (target->index()!=asset.index())
            return reject(DocumentEditCode::AssetKindMismatch,"assets","parameter edits must preserve asset type");
        targets.push_back(target);
    }
    // All allocations for rollback storage precede mutation. No document containers
    // are resized, so layer/asset addresses stay stable until validation completes.
    std::vector<Asset> priorAssets; priorAssets.reserve(targets.size());
    Layer priorLayer=std::move(*layer);
    *layer=std::move(parameters.layer);
    for (std::size_t i=0;i<targets.size();++i) {
        priorAssets.push_back(std::move(*targets[i]));
        *targets[i]=std::move(parameters.assets[i]);
    }
    const auto restore=[&] {
        *layer=std::move(priorLayer);
        for (std::size_t i=0;i<targets.size();++i) *targets[i]=std::move(priorAssets[i]);
    };
    std::optional<ValidationIssue> issue;
    try { issue=firstValidationIssue(*m_document); }
    catch (...) { restore(); throw; }
    if (issue) {
        restore();
        return reject(codeForValidationIssue(*issue),issue->path,issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setControlNetSettings(const std::string &id, ControlNetSettings settings)
{
    if (m_file) { return editFile([&](DocumentEditor &editor) { return editor.setControlNetSettings(id, std::move(settings)); }); }
    if (!requireValidDocument()) { return m_lastResult; }
    if (const auto *mlsd = findMlsdLayer(*m_document,id)) {
        if (mlsd->control == settings) { return unchanged(); }
        auto replacement = *mlsd; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *canny = findCannyLayer(*m_document,id)) {
        if (canny->control == settings) { return unchanged(); }
        auto replacement = *canny; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *scribble = findScribbleLayer(*m_document,id)) {
        if (scribble->control == settings) { return unchanged(); }
        auto replacement = *scribble; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *lineArt = findLineArtLayer(*m_document,id)) {
        if (lineArt->control == settings) { return unchanged(); }
        auto replacement = *lineArt; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *normalMap = findNormalMapLayer(*m_document,id)) {
        if (normalMap->control == settings) { return unchanged(); }
        auto replacement = *normalMap; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *shuffle = findShuffleLayer(*m_document,id)) {
        if (shuffle->control == settings) { return unchanged(); }
        auto replacement = *shuffle; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *tile = findTileLayer(*m_document,id)) {
        if (tile->control == settings) { return unchanged(); }
        auto replacement = *tile; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *reference = findReferenceLayer(*m_document,id)) {
        if (reference->control == settings) { return unchanged(); }
        auto replacement = *reference; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *ipAdapter = findIpAdapterLayer(*m_document,id)) {
        if (ipAdapter->control == settings) { return unchanged(); }
        auto replacement = *ipAdapter; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *depth = findDepthLayer(*m_document,id)) {
        if (depth->control == settings) { return unchanged(); }
        auto replacement = *depth; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    if (const auto *pose = findPoseLayer(*m_document,id)) {
        if (pose->control == settings) { return unchanged(); }
        auto replacement = *pose; replacement.control = std::move(settings);
        return replaceLayer(id,std::move(replacement));
    }
    const auto *layer = findSemanticSegmentLayer(*m_document, id);
    if (!layer) { return reject(DocumentEditCode::LayerNotFound, "layer", "ControlNet layer was not found"); }
    if (layer->control == settings) { return unchanged(); }
    auto replacement = *layer; replacement.control = std::move(settings);
    return replaceLayer(id, std::move(replacement));
}

DocumentEditResult DocumentEditor::insertStaticLayer(
    LayerProperties properties, LayerRepresentation representation,
    std::string assetIdValue, std::size_t index)
{
    switch (representation) {
    case LayerRepresentation::Embedding:
        return reject(DocumentEditCode::InvalidArgument,"representation","use insertIpAdapterLayer with an explicit adapter contract");
    case LayerRepresentation::Bitmap:
        return insertLayer(StaticBitmapLayer{std::move(properties), StaticSource{std::move(assetIdValue)}}, index);
    case LayerRepresentation::Vector:
        return insertLayer(StaticVectorLayer{std::move(properties), StaticSource{std::move(assetIdValue)}}, index);
    }
    return reject(DocumentEditCode::InvalidArgument, "layer.representation",
                  "unknown layer representation");
}

DocumentEditResult DocumentEditor::insertDynamicLayer(
    LayerProperties properties, LayerRepresentation representation,
    std::vector<KeyframePlacement> keyframes, std::size_t index)
{
    switch (representation) {
    case LayerRepresentation::Embedding:
        return reject(DocumentEditCode::InvalidArgument,"representation","use insertIpAdapterLayer with an explicit adapter contract");
    case LayerRepresentation::Bitmap:
        return insertKeyframedLayer(DynamicBitmapLayer{std::move(properties), KeyframedSource{}},
                                   std::move(keyframes), index);
    case LayerRepresentation::Vector:
        return insertKeyframedLayer(DynamicVectorLayer{std::move(properties), KeyframedSource{}},
                                   std::move(keyframes), index);
    }
    return reject(DocumentEditCode::InvalidArgument, "layer.representation",
                  "unknown layer representation");
}

DocumentEditResult DocumentEditor::insertLayer(Layer layer, std::size_t index)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerStructureFile(false, [&](DocumentEditor &editor) {
#else
        return editFile([&](DocumentEditor &editor) {
#endif
            return editor.insertLayer(std::move(layer), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::string &id = layerProperties(layer).id;
    if (id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "layer.id",
                      "layer id must not be empty");
    }
    if (findLayer(*m_document, id)) {
        return reject(DocumentEditCode::DuplicateLayerId, "layer.id",
                      "layer id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->layers.size());
    if (position > m_document->layers.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "layers",
                      "layer insertion index is outside the collection");
    }

    const FormatVersion priorVersion = m_document->formatVersion;
    if (layerProperties(layer).appearance != LayerAppearance{}
        || static_cast<unsigned>(layerProperties(layer).blendMode) > 4
        || layerProperties(layer).frameRange || !layerProperties(layer).motion.empty()
        || std::holds_alternative<VideoLayer>(layer) || std::holds_alternative<SemanticSegmentLayer>(layer) || std::holds_alternative<PoseLayer>(layer) || std::holds_alternative<NormalMapLayer>(layer) || std::holds_alternative<ShuffleLayer>(layer) || std::holds_alternative<TileLayer>(layer) || std::holds_alternative<ReferenceLayer>(layer) || std::holds_alternative<IpAdapterLayer>(layer) || std::holds_alternative<DepthLayer>(layer) || std::holds_alternative<LineArtLayer>(layer) || std::holds_alternative<CannyLayer>(layer) || std::holds_alternative<ScribbleLayer>(layer) || std::holds_alternative<MlsdLayer>(layer)) {
        m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    }
    m_document->layers.insert(
        m_document->layers.begin() + static_cast<std::ptrdiff_t>(position),
        std::move(layer));
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->layers.erase(
            m_document->layers.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertKeyframedLayer(
    Layer layer,
    std::vector<KeyframePlacement> keyframes,
    std::size_t index)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerStructureFile(true, [&](DocumentEditor &editor) {
#else
        return editFile([&](DocumentEditor &editor) {
#endif
            return editor.insertKeyframedLayer(std::move(layer), std::move(keyframes), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (!(keyframedLayerSource(layer) != nullptr)) {
        return reject(DocumentEditCode::InvalidArgument, "layer.source",
                      "atomic keyframed-layer insertion requires a keyframed source marker");
    }
    const std::string id = layerProperties(layer).id;
    if (id.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "layer.id",
                      "layer id must not be empty");
    }
    if (findLayer(*m_document, id)) {
        return reject(DocumentEditCode::DuplicateLayerId, "layer.id",
                      "layer id already exists");
    }
    const std::size_t position = insertionIndex(index, m_document->layers.size());
    if (position > m_document->layers.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "layers",
                      "layer insertion index is outside the collection");
    }

    std::sort(keyframes.begin(), keyframes.end(),
              [](const KeyframePlacement &left,
                 const KeyframePlacement &right) {
                  return left.frame < right.frame;
              });
    const FormatVersion priorVersion = m_document->formatVersion;
    if (layerProperties(layer).appearance != LayerAppearance{}
        || static_cast<unsigned>(layerProperties(layer).blendMode) > 4
        || layerProperties(layer).frameRange || !layerProperties(layer).motion.empty()
        || std::holds_alternative<VideoLayer>(layer) || std::holds_alternative<SemanticSegmentLayer>(layer) || std::holds_alternative<PoseLayer>(layer) || std::holds_alternative<NormalMapLayer>(layer) || std::holds_alternative<ShuffleLayer>(layer) || std::holds_alternative<TileLayer>(layer) || std::holds_alternative<ReferenceLayer>(layer) || std::holds_alternative<IpAdapterLayer>(layer) || std::holds_alternative<DepthLayer>(layer) || std::holds_alternative<LineArtLayer>(layer) || std::holds_alternative<CannyLayer>(layer) || std::holds_alternative<ScribbleLayer>(layer) || std::holds_alternative<MlsdLayer>(layer)) {
        m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    }
    keyframedLayerSource(layer)->frameIndices.clear();
    std::vector<Frame> priorFrames = m_document->frames;
    m_document->layers.insert(
        m_document->layers.begin() + static_cast<std::ptrdiff_t>(position),
        std::move(layer));
    for (KeyframePlacement &placement : keyframes) {
        insertFrameKeyframe(*m_document,
                            placement.frame,
                            Keyframe{id, std::move(placement.assetId)});
    }
    rebuildLayerFrameIndex(*m_document, id);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->layers.erase(
            m_document->layers.begin() + static_cast<std::ptrdiff_t>(position));
        m_document->frames = std::move(priorFrames);
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceLayer(const std::string &id, Layer layer)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceLayer(id, std::move(layer));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::optional<std::size_t> position = layerIndex(*m_document, id);
    if (!position) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (m_document->relations.locks.effective(*m_document,id)!=LayerLock::None)
        return reject(DocumentEditCode::LayerLocked,"layers","replacement cannot bypass a layer lock");
    const std::string replacementId = layerProperties(layer).id;
    if (replacementId.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "layer.id",
                      "replacement layer id must not be empty");
    }
    if (replacementId != id && findLayer(*m_document, replacementId)) {
        return reject(DocumentEditCode::DuplicateLayerId, "layer.id",
                      "replacement layer id already exists");
    }

    const FormatVersion priorVersion = m_document->formatVersion;
    if (layerProperties(layer).appearance != LayerAppearance{}
        || static_cast<unsigned>(layerProperties(layer).blendMode) > 4
        || layerProperties(layer).frameRange || !layerProperties(layer).motion.empty()
        || std::holds_alternative<VideoLayer>(layer) || std::holds_alternative<SemanticSegmentLayer>(layer) || std::holds_alternative<PoseLayer>(layer) || std::holds_alternative<NormalMapLayer>(layer) || std::holds_alternative<ShuffleLayer>(layer) || std::holds_alternative<TileLayer>(layer) || std::holds_alternative<ReferenceLayer>(layer) || std::holds_alternative<IpAdapterLayer>(layer) || std::holds_alternative<DepthLayer>(layer) || std::holds_alternative<LineArtLayer>(layer) || std::holds_alternative<CannyLayer>(layer) || std::holds_alternative<ScribbleLayer>(layer) || std::holds_alternative<MlsdLayer>(layer)) {
        m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    }
    const std::string priorId = layerProperties(m_document->layers[*position]).id;
    const bool replacementIsKeyframed = (keyframedLayerSource(layer) != nullptr);
    auto priorRelations=m_document->relations;
    auto nextRelations=priorRelations;
    if (priorId!=replacementId) nextRelations.renameLayer(priorId,replacementId);
    Layer prior = std::move(m_document->layers[*position]);
    std::vector<Frame> priorFrames = m_document->frames;
    m_document->layers[*position] = std::move(layer);
    if (priorId != replacementId) {
        renameLayerKeyframes(*m_document, priorId, replacementId);
    }
    m_document->relations=std::move(nextRelations);
    if (!replacementIsKeyframed) {
        removeLayerKeyframes(*m_document, replacementId);
    } else {
        rebuildLayerFrameIndex(*m_document, replacementId);
    }
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->layers[*position] = std::move(prior);
        m_document->frames = std::move(priorFrames);
        m_document->relations=std::move(priorRelations);
        m_document->formatVersion = priorVersion;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::renameLayer(const std::string &id,
                                               std::string replacementId)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.renameLayer(id, std::move(replacementId));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (id == replacementId) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers.id","layer structure is locked");
    if (replacementId.empty()) {
        return reject(DocumentEditCode::InvalidArgument, "layer.id",
                      "replacement layer id must not be empty");
    }
    if (findLayer(*m_document, replacementId)) {
        return reject(DocumentEditCode::DuplicateLayerId, "layer.id",
                      "replacement layer id already exists");
    }
    auto relations=m_document->relations;
    relations.renameLayer(id,replacementId);
    layerProperties(*layer).id = replacementId;
    renameLayerKeyframes(*m_document, id, replacementId);
    rebuildLayerFrameIndex(*m_document, replacementId);
    m_document->relations=std::move(relations);
    return applied();
}

DocumentEditResult DocumentEditor::setLayerName(const std::string &id,
                                                std::string name)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerFile(id, [&](DocumentEditor &editor) {
            return editor.setLayerName(id, std::move(name));
        });
#else
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerName(id, std::move(name));
        });
#endif
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (properties.name == name) {
        return unchanged();
    }
    if (m_document->relations.locks.effective(*m_document,id)==LayerLock::All)
        return reject(DocumentEditCode::LayerLocked,"layers.name","layer is fully locked");
    properties.name = std::move(name);
    return applied();
}

DocumentEditResult DocumentEditor::setLayerVisible(const std::string &id, bool visible)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerFile(id, [&](DocumentEditor &editor) {
            return editor.setLayerVisible(id, visible);
        });
#else
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerVisible(id, visible);
        });
#endif
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (properties.visible == visible) {
        return unchanged();
    }
    if (m_document->relations.locks.effective(*m_document,id)==LayerLock::All)
        return reject(DocumentEditCode::LayerLocked,"layers.visible","layer is fully locked");
    properties.visible = visible;
    return applied();
}

DocumentEditResult DocumentEditor::setLayerOpacity(const std::string &id, double opacity)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerFile(id, [&](DocumentEditor &editor) {
            return editor.setLayerOpacity(id, opacity);
        });
#else
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerOpacity(id, opacity);
        });
#endif
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (properties.opacity == opacity) {
        return unchanged();
    }
    if (m_document->relations.locks.effective(*m_document,id)==LayerLock::All)
        return reject(DocumentEditCode::LayerLocked,"layers.opacity","layer is fully locked");
    const double prior = properties.opacity;
    properties.opacity = opacity;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        properties.opacity = prior;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setLayerTransform(const std::string &id,
                                                     AffineTransform transform)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerFile(id, [&](DocumentEditor &editor) {
            return editor.setLayerTransform(id, transform);
        });
#else
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerTransform(id, transform);
        });
#endif
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (sameTransform(properties.transform, transform)) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Transform))
        return reject(DocumentEditCode::LayerLocked,"layers.transform","layer transform is locked");
    const AffineTransform prior = properties.transform;
    properties.transform = transform;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        properties.transform = prior;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setLayerBlendMode(const std::string &id,
                                                     RasterBlendMode blendMode)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerFile(id, [&](DocumentEditor &editor) {
            return editor.setLayerBlendMode(id, blendMode);
        });
#else
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerBlendMode(id, blendMode);
        });
#endif
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (properties.blendMode == blendMode) {
        return unchanged();
    }
    if (m_document->relations.locks.effective(*m_document,id)==LayerLock::All)
        return reject(DocumentEditCode::LayerLocked,"layers.blendMode","layer is fully locked");
    const RasterBlendMode prior = properties.blendMode;
    const auto priorVersion = m_document->formatVersion;
    if (static_cast<unsigned>(blendMode) > 4)
        m_document->formatVersion.minor = CurrentFormatMinor;
    properties.blendMode = blendMode;
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        properties.blendMode = prior;
        m_document->formatVersion = priorVersion;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setLayerAppearance(const std::string &id, LayerAppearance appearance)
{
    if (m_file) return editFile([&](DocumentEditor &editor) { return editor.setLayerAppearance(id, appearance); });
    if (!requireValidDocument()) return m_lastResult;
    auto *layer = findLayer(*m_document, id);
    if (!layer) return reject(DocumentEditCode::LayerNotFound, "layers", "layer was not found");
    auto &current = layerProperties(*layer).appearance;
    if (current == appearance) return unchanged();
    const auto locks=m_document->relations.locks.effective(*m_document,id);
    if (hasLayerLock(locks,LayerLock::Pixels) || hasLayerLock(locks,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"layers.appearance","layer pixel or transparency protection blocks appearance changes");
    const auto version = m_document->formatVersion;
    auto authorship=m_document->authorship;
    auto lastResult=m_lastResult;
    const auto revision=m_revision;
    using std::swap; swap(current,appearance);
    bool candidateInstalled=true;
    try {
        m_document->formatVersion.minor = CurrentFormatMinor;
        if (const auto issue = firstValidationIssue(*m_document)) {
            swap(current,appearance); candidateInstalled=false; m_document->formatVersion = version;
            return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
        }
        return applied();
    } catch (...) {
        if (candidateInstalled) swap(current,appearance);
        swap(m_document->authorship,authorship);
        m_document->formatVersion=version; m_lastResult=std::move(lastResult); m_revision=revision;
        throw;
    }
}

DocumentEditResult DocumentEditor::setLayerFrameRange(
    const std::string &id,
    std::optional<LayerFrameRange> frameRange)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setLayerFrameRange(id, frameRange);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    LayerProperties &properties = layerProperties(*layer);
    if (properties.frameRange == frameRange) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers.frameRange","layer structure is locked");

    const FormatVersion priorVersion = m_document->formatVersion;
    std::optional<LayerFrameRange> prior = properties.frameRange;
    if (frameRange) {
        m_document->formatVersion = {CurrentFormatMajor, CurrentFormatMinor};
    }
    properties.frameRange = std::move(frameRange);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        properties.frameRange = std::move(prior);
        m_document->formatVersion = priorVersion;
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setStaticSource(const std::string &id,
                                                   std::string assetIdValue)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setStaticSource(id, std::move(assetIdValue));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (const auto *source = staticLayerSource(*layer);
        source && source->assetId == assetIdValue) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers.source","layer structure is locked");
    Layer prior = *layer;
    const std::string layerId = id;
    std::vector<Frame> priorFrames = m_document->frames;
    setLayerSource(*layer, StaticSource{std::move(assetIdValue)});
    removeLayerKeyframes(*m_document, layerId);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        *layer = std::move(prior);
        m_document->frames = std::move(priorFrames);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setKeyframedSource(const std::string &id,
                                                      std::vector<KeyframePlacement> keyframes)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setKeyframedSource(id, std::move(keyframes));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    std::sort(keyframes.begin(), keyframes.end(),
              [](const KeyframePlacement &left,
                 const KeyframePlacement &right) {
                  return left.frame < right.frame;
              });
    if (const auto *source = keyframedLayerSource(*layer);
        source && sameKeyframes(keyframePlacements(*m_document, id), keyframes)) {
        return unchanged();
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers.source","layer structure is locked");
    Layer prior = *layer;
    const std::string layerId = id;
    std::vector<Frame> priorFrames = m_document->frames;
    setLayerSource(*layer, KeyframedSource{});
    removeLayerKeyframes(*m_document, layerId);
    for (KeyframePlacement &placement : keyframes) {
        insertFrameKeyframe(*m_document,
                            placement.frame,
                            Keyframe{layerId, std::move(placement.assetId)});
    }
    rebuildLayerFrameIndex(*m_document, layerId);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        *layer = std::move(prior);
        m_document->frames = std::move(priorFrames);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::moveLayer(const std::string &id,
                                             std::size_t destinationIndex)
{
    if (m_file) {
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerStructureFile(false, [&](DocumentEditor &editor) {
#else
        return editFile([&](DocumentEditor &editor) {
#endif
            return editor.moveLayer(id, destinationIndex);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::optional<std::size_t> sourceIndex = layerIndex(*m_document, id);
    if (!sourceIndex) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (destinationIndex >= m_document->layers.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "layers",
                      "layer destination index is outside the collection");
    }
    if (*sourceIndex == destinationIndex) {
        return unchanged();
    }
    for (std::size_t i=std::min(*sourceIndex,destinationIndex);i<=std::max(*sourceIndex,destinationIndex);++i)
        if (hasLayerLock(m_document->relations.locks.effective(*m_document,layerProperties(m_document->layers[i]).id),LayerLock::Structure))
            return reject(DocumentEditCode::LayerLocked,"layers","a layer in the affected order is locked");
    moveElement(m_document->layers, *sourceIndex, destinationIndex);
    if (const auto issue=firstValidationIssue(*m_document)) {
        moveElement(m_document->layers,destinationIndex,*sourceIndex);
        return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::removeLayer(const std::string &id)
{
    if (m_file) {
        if (!m_document->relations.empty())
            return editFile([&](DocumentEditor &editor) { return editor.removeLayer(id); });
#ifdef IISHAREDCANVAS_NATIVE_API
        return editLayerStructureFile(true, [&](DocumentEditor &editor) {
#else
        return editFile([&](DocumentEditor &editor) {
#endif
            return editor.removeLayer(id);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const std::optional<std::size_t> position = layerIndex(*m_document, id);
    if (!position) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    auto relations=m_document->relations;
    relations.removeLayer(id);
    auto oldRelations=m_document->relations;
    auto oldLayers=m_document->layers;
    auto oldFrames=m_document->frames;
    auto oldAuthorship=m_document->authorship;
    const auto oldVersion=m_document->formatVersion;
    bool restored=false;
    const auto rollback=[&] {
        if (restored) return;
        using std::swap;
        swap(m_document->relations,oldRelations); swap(m_document->layers,oldLayers);
        swap(m_document->frames,oldFrames); swap(m_document->authorship,oldAuthorship);
        m_document->formatVersion=oldVersion;
        restored=true;
    };
    try {
        m_document->relations=std::move(relations);
        removeLayerKeyframes(*m_document, id);
        m_document->layers.erase(m_document->layers.begin() + static_cast<std::ptrdiff_t>(*position));
        if (const auto issue=firstValidationIssue(*m_document)) {
            rollback(); return reject(DocumentEditCode::ValidationRejected,issue->path,issue->message);
        }
        return applied();
    } catch (...) { rollback(); throw; }
}

DocumentEditResult DocumentEditor::insertKeyframe(const std::string &id,
                                                  FrameIndex frame,
                                                  std::string assetIdValue)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertKeyframe(id, frame, std::move(assetIdValue));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    auto *source = keyframedLayerSource(*layer);
    if (!source) {
        return reject(DocumentEditCode::SourceNotKeyframed, "layer.source",
                      "layer source is not keyframed");
    }
    if (findKeyframe(*m_document, id, frame)) {
        return reject(DocumentEditCode::DuplicateKeyframe, "frames",
                      "a keyframe already exists at the requested frame");
    }
    const std::vector<FrameIndex> priorFrameIndices = source->frameIndices;
    std::vector<Frame> priorFrames = m_document->frames;
    insertFrameKeyframe(*m_document,
                        frame,
                        Keyframe{id, std::move(assetIdValue)});
    rebuildLayerFrameIndex(*m_document, id);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->frames = std::move(priorFrames);
        source->frameIndices = priorFrameIndices;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setKeyframeAsset(const std::string &id,
                                                    FrameIndex frame,
                                                    std::string assetIdValue)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setKeyframeAsset(id, frame, std::move(assetIdValue));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    if (!(keyframedLayerSource(*layer) != nullptr)) {
        return reject(DocumentEditCode::SourceNotKeyframed, "layer.source",
                      "layer source is not keyframed");
    }
    Keyframe *keyframe = findKeyframe(*m_document, id, frame);
    if (!keyframe) {
        return reject(DocumentEditCode::KeyframeNotFound, "frames",
                      "keyframe was not found");
    }
    if (keyframe->assetId == assetIdValue) {
        return unchanged();
    }
    std::string prior = std::move(keyframe->assetId);
    keyframe->assetId = std::move(assetIdValue);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        keyframe->assetId = std::move(prior);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::setDynamicFrameContent(const std::string &id,
                                                          FrameIndex frame,
                                                          RasterAsset content)
{
    return setDynamicFrameContentImpl(id, frame, std::move(content));
}

DocumentEditResult DocumentEditor::setDynamicFrameContent(const std::string &id,
                                                          FrameIndex frame,
                                                          VectorAsset content)
{
    return setDynamicFrameContentImpl(id, frame, std::move(content));
}

DocumentEditResult DocumentEditor::setDynamicFrameContentImpl(const std::string &id,
                                                              FrameIndex frame,
                                                              Asset content)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.setDynamicFrameContentImpl(id, frame, std::move(content));
        });
    }
    if (!requireValidDocument()) return m_lastResult;
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    Layer *layer = findLayer(*m_document, id);
    if (!layer) return reject(DocumentEditCode::LayerNotFound, "layers", "layer was not found");
    auto *source = keyframedLayerSource(*layer);
    if (!source) return reject(DocumentEditCode::SourceNotKeyframed, "layer.source", "layer source is not keyframed");
    if (contentKind(*layer) != contentKind(content))
        return reject(DocumentEditCode::AssetKindMismatch, "content", "frame content must match the layer kind");
    if (frame >= m_document->timeline.frameCount)
        return reject(DocumentEditCode::IndexOutOfRange, "frame", "frame is outside the document timeline");
    const std::string newId = assetId(content);
    if (newId.empty()) return reject(DocumentEditCode::InvalidArgument, "content.id", "asset id must not be empty");
    if (findAsset(*m_document, newId))
        return reject(DocumentEditCode::DuplicateAssetId, "content.id", "frame content requires a fresh asset id");

    // Only the new payload and the frame references change. Existing assets are
    // never copied or overwritten; the complete edit is one authorship/revision.
    auto priorFrames = m_document->frames;
    auto priorIndices = source->frameIndices;
    m_document->assets.push_back(std::move(content));
    if (auto *key = findKeyframe(*m_document, id, frame)) key->assetId = newId;
    else insertFrameKeyframe(*m_document, frame, {id, newId});
    rebuildLayerFrameIndex(*m_document, id);
    if (const auto issue = firstValidationIssue(*m_document)) {
        m_document->assets.pop_back();
        m_document->frames = std::move(priorFrames);
        source->frameIndices = std::move(priorIndices);
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::moveKeyframe(const std::string &id,
                                                FrameIndex frame,
                                                FrameIndex destinationFrame)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.moveKeyframe(id, frame, destinationFrame);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    auto *source = keyframedLayerSource(*layer);
    if (!source) {
        return reject(DocumentEditCode::SourceNotKeyframed, "layer.source",
                      "layer source is not keyframed");
    }
    const std::vector<FrameIndex> priorFrameIndices = source->frameIndices;
    Keyframe *keyframe = findKeyframe(*m_document, id, frame);
    if (!keyframe) {
        return reject(DocumentEditCode::KeyframeNotFound, "frames",
                      "keyframe was not found");
    }
    if (frame == destinationFrame) {
        return unchanged();
    }
    if (findKeyframe(*m_document, id, destinationFrame)) {
        return reject(DocumentEditCode::DuplicateKeyframe, "frames",
                      "a keyframe already exists at the destination frame");
    }
    std::vector<Frame> priorFrames = m_document->frames;
    std::string assetIdValue = keyframe->assetId;
    eraseFrameKeyframe(*m_document, frame, id);
    insertFrameKeyframe(*m_document,
                        destinationFrame,
                        Keyframe{id, std::move(assetIdValue)});
    rebuildLayerFrameIndex(*m_document, id);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->frames = std::move(priorFrames);
        source->frameIndices = priorFrameIndices;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::removeKeyframe(const std::string &id,
                                                  FrameIndex frame)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.removeKeyframe(id, frame);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    if (hasLayerLock(m_document->relations.locks.effective(*m_document,id),LayerLock::Structure))
        return reject(DocumentEditCode::LayerLocked,"layers","layer structure is locked");
    Layer *layer = findLayer(*m_document, id);
    if (!layer) {
        return reject(DocumentEditCode::LayerNotFound, "layers",
                      "layer was not found");
    }
    auto *source = keyframedLayerSource(*layer);
    if (!source) {
        return reject(DocumentEditCode::SourceNotKeyframed, "layer.source",
                      "layer source is not keyframed");
    }
    const std::vector<FrameIndex> priorFrameIndices = source->frameIndices;
    if (!findKeyframe(*m_document, id, frame)) {
        return reject(DocumentEditCode::KeyframeNotFound, "frames",
                      "keyframe was not found");
    }
    std::vector<Frame> priorFrames = m_document->frames;
    eraseFrameKeyframe(*m_document, frame, id);
    rebuildLayerFrameIndex(*m_document, id);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        m_document->frames = std::move(priorFrames);
        source->frameIndices = priorFrameIndices;
        return reject(codeForValidationIssue(*issue), issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::insertVectorPath(const std::string &id,
                                                    VectorPath path,
                                                    std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.insertVectorPath(id, std::move(path), index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *vector = std::get_if<VectorAsset>(asset);
    if (!vector) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not vector content");
    }
    if (vector->shape)
        return reject(DocumentEditCode::ValidationRejected,"asset.paths",
                      "compound shape operand indices must remain stable");
    const std::size_t position = insertionIndex(index, vector->paths.size());
    if (position > vector->paths.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "asset.paths",
                      "path insertion index is outside the collection");
    }
    vector->paths.insert(
        vector->paths.begin() + static_cast<std::ptrdiff_t>(position),
        std::move(path));
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        vector->paths.erase(
            vector->paths.begin() + static_cast<std::ptrdiff_t>(position));
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::replaceVectorPath(const std::string &id,
                                                     std::size_t index,
                                                     VectorPath path)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.replaceVectorPath(id, index, std::move(path));
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *vector = std::get_if<VectorAsset>(asset);
    if (!vector) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not vector content");
    }
    if (index >= vector->paths.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "asset.paths",
                      "path index is outside the collection");
    }
    VectorPath prior = std::move(vector->paths[index]);
    vector->paths[index] = std::move(path);
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        vector->paths[index] = std::move(prior);
        return reject(DocumentEditCode::ValidationRejected, issue->path, issue->message);
    }
    return applied();
}

DocumentEditResult DocumentEditor::moveVectorPath(const std::string &id,
                                                  std::size_t index,
                                                  std::size_t destinationIndex)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.moveVectorPath(id, index, destinationIndex);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *vector = std::get_if<VectorAsset>(asset);
    if (!vector) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not vector content");
    }
    if (vector->shape)
        return reject(DocumentEditCode::ValidationRejected,"asset.paths",
                      "compound shape operand indices must remain stable");
    if (index >= vector->paths.size() || destinationIndex >= vector->paths.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "asset.paths",
                      "path source or destination index is outside the collection");
    }
    if (index == destinationIndex) {
        return unchanged();
    }
    moveElement(vector->paths, index, destinationIndex);
    return applied();
}

DocumentEditResult DocumentEditor::removeVectorPath(const std::string &id,
                                                    std::size_t index)
{
    if (m_file) {
        return editFile([&](DocumentEditor &editor) {
            return editor.removeVectorPath(id, index);
        });
    }
    if (!requireValidDocument()) {
        return m_lastResult;
    }
    const auto contentLock=m_document->relations.locks.assetLocks(*m_document,id);
    if (hasLayerLock(contentLock,LayerLock::Pixels) || hasLayerLock(contentLock,LayerLock::Transparency))
        return reject(DocumentEditCode::LayerLocked,"assets","a referencing layer protects this content");
    Asset *asset = findAsset(*m_document, id);
    if (!asset) {
        return reject(DocumentEditCode::AssetNotFound, "assets",
                      "asset was not found");
    }
    auto *vector = std::get_if<VectorAsset>(asset);
    if (!vector) {
        return reject(DocumentEditCode::AssetKindMismatch, "assets",
                      "asset is not vector content");
    }
    if (vector->shape)
        return reject(DocumentEditCode::ValidationRejected,"asset.paths",
                      "compound shape operand indices must remain stable");
    if (index >= vector->paths.size()) {
        return reject(DocumentEditCode::IndexOutOfRange, "asset.paths",
                      "path index is outside the collection");
    }
    vector->paths.erase(vector->paths.begin() + static_cast<std::ptrdiff_t>(index));
    return applied();
}

DocumentEditResult DocumentEditor::reject(DocumentEditCode code,
                                          std::string path,
                                          std::string message)
{
    m_lastResult = {code, false, std::move(path), std::move(message)};
    return m_lastResult;
}

DocumentEditResult DocumentEditor::editFile(
    const std::function<DocumentEditResult(DocumentEditor &)> &edit)
{
    if (!isBound()) {
        return reject(DocumentEditCode::NotBound, "file", "the working-file binding is no longer valid");
    }
    DocumentEditor working = *this;
    working.m_file = nullptr;
    working.m_lastResult = {};
    const auto result = m_file->edit([&](Document &draft) {
        working.m_document = &draft;
        return edit(working).ok();
    });
    if (!working.m_lastResult.ok()) {
        return m_lastResult = std::move(working.m_lastResult);
    }
    if (!result.ok()) {
        return reject(DocumentEditCode::PersistenceFailed, "file", result.message);
    }
    m_revision = working.m_revision;
    m_lastResult = std::move(working.m_lastResult);
    return m_lastResult;
}

#ifdef IISHAREDCANVAS_NATIVE_API
DocumentEditResult DocumentEditor::editLayerFile(
    const std::string &layerId,
    const std::function<DocumentEditResult(DocumentEditor &)> &edit)
{
    if (!isBound())
        return reject(DocumentEditCode::NotBound, "file", "the working-file binding is no longer valid");
    DocumentEditor working = *this;
    working.m_file = nullptr;
    working.m_lastResult = {};
    bool fallback = false;
    const auto result = m_file->editLayerPropertiesImpl(layerId, [&](Document &document) {
        working.m_document = &document;
        return edit(working).ok();
    }, fallback);
    if (fallback) return editFile(edit);
    if (!working.m_lastResult.ok()) return m_lastResult = std::move(working.m_lastResult);
    if (!result.ok()) return reject(DocumentEditCode::PersistenceFailed, "file", result.message);
    m_revision = working.m_revision;
    m_lastResult = std::move(working.m_lastResult);
    return m_lastResult;
}

DocumentEditResult DocumentEditor::editLayerStructureFile(
    bool changesFrames, const std::function<DocumentEditResult(DocumentEditor &)> &edit)
{
    if (!isBound())
        return reject(DocumentEditCode::NotBound, "file", "the working-file binding is no longer valid");
    DocumentEditor working = *this;
    working.m_file = nullptr;
    working.m_lastResult = {};
    bool fallback = false;
    const auto result = m_file->editLayerStructureImpl([&](Document &document) {
        working.m_document = &document;
        return edit(working).ok();
    }, changesFrames, fallback);
    if (fallback) return editFile(edit);
    if (!working.m_lastResult.ok()) return m_lastResult = std::move(working.m_lastResult);
    if (!result.ok()) return reject(DocumentEditCode::PersistenceFailed, "file", result.message);
    m_revision = working.m_revision;
    m_lastResult = std::move(working.m_lastResult);
    return m_lastResult;
}
#endif

DocumentEditResult DocumentEditor::unchanged()
{
    m_lastResult = {};
    return m_lastResult;
}

DocumentEditResult DocumentEditor::setFileAuthor(const DocumentFileAuthor &author)
{
    if (m_file) {
        return editFile([&](DocumentEditor &working) { return working.setFileAuthor(author); });
    }
    if (!requireValidDocument()) return m_lastResult;
    try {
        if (!m_document->authorship.setAuthor(author)) return unchanged();
        m_document->formatVersion.minor = CurrentFormatMinor;
        return applied(false);
    } catch (const std::exception &error) {
        return reject(DocumentEditCode::InvalidArgument, "authorship", error.what());
    }
}

DocumentEditResult DocumentEditor::applied(bool recordAuthorship)
{
    if (recordAuthorship) recordDocumentChange(*m_document);
    ++m_revision;
    m_lastResult = {DocumentEditCode::None, true, {}, {}};
    return m_lastResult;
}

bool DocumentEditor::requireValidDocument()
{
    if (!isBound()) {
        (void)reject(DocumentEditCode::NotBound, "document",
                     "no document is bound to the editor");
        return false;
    }
    if (const std::optional<ValidationIssue> issue = firstValidationIssue(*m_document)) {
        (void)reject(DocumentEditCode::InvalidDocument, issue->path, issue->message);
        return false;
    }
    return true;
}

} // namespace iiSharedCanvas
