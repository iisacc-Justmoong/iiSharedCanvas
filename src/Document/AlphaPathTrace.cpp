#include "Document/AlphaPathTrace.h"
#include <array>
#include <limits>
#include <new>
#include <unordered_map>
#include <utility>
#include <vector>

namespace iiSharedCanvas {
namespace {
struct Edge final {std::uint32_t x=0,y=0;std::uint8_t direction=0;bool used=false;};
constexpr std::size_t missing=std::numeric_limits<std::size_t>::max();
using Outgoing=std::array<std::size_t,4>;
std::uint64_t vertex(std::uint32_t x,std::uint32_t y) noexcept {return (std::uint64_t(y)<<32)|x;}
Point point(std::uint32_t x,std::uint32_t y) noexcept {return {double(x),double(y)};}
} // namespace

AlphaPathTraceResult AlphaPathTrace::execute(const AlphaPathTraceRequest& request) const {
    const auto& image=request.raster;const auto& limits=request.limits;
    if (request.assetId.empty() || image.width<=0 || image.height<=0 || !limits.minimumAlpha ||
        !limits.maximumPixels || !limits.maximumEdges || !limits.maximumCommands)
        return {{},"Invalid alpha tracing request"};
    const auto count=std::uint64_t(image.width)*std::uint64_t(image.height);
    if (count>limits.maximumPixels || count!=image.pixels.size()) return {{},"Alpha tracing exceeds the pixel budget"};
    try {
        std::vector<Edge> edges;
        std::unordered_map<std::uint64_t,Outgoing> outgoing;
        const auto inside=[&](int x,int y) {
            return x>=0 && y>=0 && x<image.width && y<image.height &&
                (image.pixels[std::size_t(y)*std::size_t(image.width)+std::size_t(x)]>>24)>=limits.minimumAlpha;
        };
        const auto add=[&](std::uint32_t x,std::uint32_t y,std::uint8_t direction)->bool {
            if (edges.size()>=limits.maximumEdges) return false;
            auto [at,inserted]=outgoing.try_emplace(vertex(x,y),Outgoing{missing,missing,missing,missing});
            if (at->second[direction]!=missing) return false;
            at->second[direction]=edges.size();edges.push_back({x,y,direction,false});return true;
        };
        for (int y=0;y<image.height;++y) for (int x=0;x<image.width;++x) {
            if (!inside(x,y)) continue;
            const auto xx=std::uint32_t(x),yy=std::uint32_t(y);
            if ((!inside(x,y-1) && !add(xx,yy,0)) || (!inside(x+1,y) && !add(xx+1,yy,1)) ||
                (!inside(x,y+1) && !add(xx+1,yy+1,2)) || (!inside(x-1,y) && !add(xx,yy+1,3)))
                return {{},"Alpha tracing exceeds the edge budget"};
        }
        if (edges.empty()) return {{},"The source has no visible alpha contour"};
        VectorPath path;path.fill=SolidPaint{0xffffffffU};
        const auto append=[&](PathCommand command)->bool {
            if (path.commands.size()>=limits.maximumCommands) return false;
            path.commands.push_back(std::move(command));return true;
        };
        for (std::size_t first=0;first<edges.size();++first) {
            if (edges[first].used) continue;
            if (!append(MoveTo{point(edges[first].x,edges[first].y)})) return {{},"Alpha tracing exceeds the command budget"};
            auto current=first;
            for (;;) {
                auto& edge=edges[current];
                if (edge.used) return {{},"Alpha contour is not closed"};
                edge.used=true;
                auto x=edge.x,y=edge.y;
                switch(edge.direction) {case 0:++x;break;case 1:++y;break;case 2:--x;break;default:--y;break;}
                const auto found=outgoing.find(vertex(x,y));
                if (found==outgoing.end()) return {{},"Alpha contour is not closed"};
                std::size_t next=missing;
                for (const auto turn:std::array<unsigned,4>{1,0,3,2}) {
                    const auto candidate=found->second[(edge.direction+turn)%4];
                    if (candidate!=missing && (candidate==first || !edges[candidate].used)) {next=candidate;break;}
                }
                if (next==missing) return {{},"Alpha contour is not closed"};
                if (next==first) {
                    if (!append(ClosePath{})) return {{},"Alpha tracing exceeds the command budget"};
                    break;
                }
                if (edges[next].direction!=edge.direction && !append(LineTo{point(x,y)}))
                    return {{},"Alpha tracing exceeds the command budget"};
                current=next;
            }
        }
        VectorAsset result;result.id=request.assetId;result.viewport={image.width,image.height};
        result.paths.push_back(std::move(path));return {std::move(result),{}};
    } catch (const std::bad_alloc&) {return {{},"Insufficient memory to trace the alpha contour"};}
      catch (...) {return {{},"Cannot trace the alpha contour"};}
}
} // namespace iiSharedCanvas
