#include "Document/ShapeMerge.h"
#include <clipper2/clipper.engine.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <variant>

namespace iiSharedCanvas {
namespace {
namespace clip=Clipper2Lib;
struct Failure final : std::runtime_error {using std::runtime_error::runtime_error;};

bool finite(Point p) {return std::isfinite(p.x) && std::isfinite(p.y);}
Point map(AffineTransform t,Point p) {
    Point result{t.m11*p.x+t.m21*p.y+t.translationX,t.m12*p.x+t.m22*p.y+t.translationY};
    if (!finite(result)) throw Failure("Shape coordinates exceed their numeric range");
    return result;
}
AffineTransform compose(AffineTransform a,AffineTransform b) {
    AffineTransform value{a.m11*b.m11+a.m21*b.m12,a.m12*b.m11+a.m22*b.m12,
        a.m11*b.m21+a.m21*b.m22,a.m12*b.m21+a.m22*b.m22,
        a.m11*b.translationX+a.m21*b.translationY+a.translationX,
        a.m12*b.translationX+a.m22*b.translationY+a.translationY};
    if (!std::isfinite(value.m11) || !std::isfinite(value.m12) || !std::isfinite(value.m21) ||
        !std::isfinite(value.m22) || !std::isfinite(value.translationX) || !std::isfinite(value.translationY))
        throw Failure("Shape transformation exceeds its numeric range");
    return value;
}
Point midpoint(Point a,Point b) {return {a.x/2+b.x/2,a.y/2+b.y/2};}
double distanceToSegment(Point point,Point a,Point b) {
    const auto dx=b.x-a.x,dy=b.y-a.y,scale=std::hypot(dx,dy);
    if (!std::isfinite(scale)) throw Failure("Shape curve exceeds its numeric range");
    if (scale==0) return std::hypot(point.x-a.x,point.y-a.y);
    const auto nx=dx/scale,ny=dy/scale;
    const auto along=(point.x-a.x)*nx+(point.y-a.y)*ny;
    const auto clamped=std::clamp(along,0.,scale);
    return std::hypot(point.x-a.x-clamped*nx,point.y-a.y-clamped*ny);
}

// Each context owns its complexity budget and integer coordinate grid. The
// caller chooses the error tolerance; no mutable geometry escapes this value.
struct Context final {
    ShapeMergeLimits limits;
    double scale;
    std::size_t segments=0;
    std::uint64_t work=0;
    void charge(std::size_t a,std::size_t b) {
        if (!a || !b) return;
        if (a>limits.maximumOverlayWork || b>limits.maximumOverlayWork/a ||
            std::uint64_t(a)*b>limits.maximumOverlayWork-work)
            throw Failure("Shape merge exceeds its Boolean work budget");
        work+=std::uint64_t(a)*b;
    }
    std::size_t count(const clip::Paths64& paths) const {
        std::size_t result=0;
        for (const auto& path:paths) {
            if (path.size()>limits.maximumSegments-result) throw Failure("Shape merge exceeds its output budget");
            result+=path.size();
        }
        return result;
    }
    void append(std::vector<Point>& contour,Point point) {
        if (!finite(point)) throw Failure("Shape contains a nonfinite point");
        if (!contour.empty() && contour.back().x==point.x && contour.back().y==point.y) return;
        if (segments>=limits.maximumSegments) throw Failure("Shape merge exceeds its segment budget");
        ++segments;contour.push_back(point);
    }
    void cubic(std::vector<Point>& contour,Point a,Point b,Point c,Point d,std::uint32_t depth) {
        // Half the tolerance is reserved for intersections and integer rounding.
        if (distanceToSegment(b,a,d)<=limits.curveTolerance/2 && distanceToSegment(c,a,d)<=limits.curveTolerance/2) {
            append(contour,d);return;
        }
        if (depth>=limits.maximumSubdivisionDepth) throw Failure("Shape curve cannot meet the requested tolerance");
        const auto ab=midpoint(a,b),bc=midpoint(b,c),cd=midpoint(c,d);
        const auto abc=midpoint(ab,bc),bcd=midpoint(bc,cd),middle=midpoint(abc,bcd);
        cubic(contour,a,ab,abc,middle,depth+1);cubic(contour,middle,bcd,cd,d,depth+1);
    }
    clip::Point64 integer(Point point) const {
        // Clipper retains robust intersections well below its integer limit.
        // Refuse coordinates for which this grid cannot preserve the tolerance.
        constexpr double coordinateLimit=1e14;
        const auto x=point.x*scale,y=point.y*scale;
        if (!std::isfinite(x) || !std::isfinite(y) || std::abs(x)>coordinateLimit || std::abs(y)>coordinateLimit)
            throw Failure("Shape coordinates exceed the precision grid");
        return {static_cast<std::int64_t>(std::round(x)),static_cast<std::int64_t>(std::round(y))};
    }
    clip::Paths64 overlay(const clip::Paths64& left,const clip::Paths64& right,ShapeExpressionKind op) {
        if (left.empty()) return op==ShapeExpressionKind::Union || op==ShapeExpressionKind::ExclusiveOr ? right : clip::Paths64{};
        if (right.empty()) return op==ShapeExpressionKind::Intersect ? clip::Paths64{} : left;
        charge(count(left),count(right));
        const auto kind=op==ShapeExpressionKind::Union ? clip::ClipType::Union :
            op==ShapeExpressionKind::Subtract ? clip::ClipType::Difference :
            op==ShapeExpressionKind::Intersect ? clip::ClipType::Intersection :
            op==ShapeExpressionKind::ExclusiveOr ? clip::ClipType::Xor : clip::ClipType::NoClip;
        if (kind==clip::ClipType::NoClip) throw Failure("Invalid shape Boolean operation");
        clip::Clipper64 clipper;clipper.AddSubject(left);clipper.AddClip(right);
        clip::Paths64 result;
        if (!clipper.Execute(kind,clip::FillRule::EvenOdd,result)) throw Failure("Cannot calculate the shape Boolean operation");
        (void)count(result);
        return result;
    }
    clip::Paths64 path(const VectorPath& path,AffineTransform transform) {
        if (!path.fill || path.stroke || path.commands.empty()) throw Failure("Shape paths require fills without strokes");
        clip::Paths64 contours;std::vector<Point> contour;Point current{};bool open=false;
        const auto finish=[&] {
            if (!open || contour.size()<3) throw Failure("Shape contours must be closed and nonempty");
            clip::Path64 polygon;polygon.reserve(contour.size());
            for (const auto& point:contour) polygon.push_back(integer(point));
            contours.push_back(std::move(polygon));contour.clear();open=false;
        };
        for (const auto& command:path.commands) std::visit([&](const auto& item) {
            using T=std::decay_t<decltype(item)>;
            if constexpr (std::is_same_v<T,MoveTo>) {
                if (open) throw Failure("Shape contour is not closed");
                current=map(transform,item.point);open=true;append(contour,current);
            } else if constexpr (std::is_same_v<T,LineTo>) {
                if (!open) throw Failure("Shape contour has no start");
                current=map(transform,item.point);append(contour,current);
            } else if constexpr (std::is_same_v<T,QuadraticTo>) {
                if (!open) throw Failure("Shape contour has no start");
                const auto control=map(transform,item.control),end=map(transform,item.end);
                const Point b{current.x+(control.x-current.x)*2/3,current.y+(control.y-current.y)*2/3};
                const Point c{end.x+(control.x-end.x)*2/3,end.y+(control.y-end.y)*2/3};
                cubic(contour,current,b,c,end,0);current=end;
            } else if constexpr (std::is_same_v<T,CubicTo>) {
                if (!open) throw Failure("Shape contour has no start");
                const auto b=map(transform,item.control1),c=map(transform,item.control2),end=map(transform,item.end);
                cubic(contour,current,b,c,end,0);current=end;
            } else if constexpr (std::is_same_v<T,ClosePath>) finish();
        },command);
        if (open) throw Failure("Shape contour is not closed");
        // Normalize even-odd contours, including intersections and holes, once
        // on the same grid used by every later expression operation.
        const auto size=count(contours);charge(size,size);
        clip::Clipper64 clipper;clipper.AddSubject(contours);clip::Paths64 result;
        if (!clipper.Execute(clip::ClipType::Union,clip::FillRule::EvenOdd,result))
            throw Failure("Cannot normalize the shape contours");
        (void)count(result);
        return result;
    }
};
}

ShapeCombinationResult ShapeMerge::execute(const ShapeMergeRequest& request) const {
    try {
        const auto& asset=request.asset;const auto& limits=request.limits;
        if (!asset.shape || !limits.maximumSegments || !limits.maximumNodes || !limits.maximumOverlayWork ||
            !limits.maximumSubdivisionDepth || limits.maximumSubdivisionDepth>32 ||
            !std::isfinite(limits.curveTolerance) || limits.curveTolerance<=0 ||
            asset.shape->nodes.size()>limits.maximumNodes || asset.shape->nodes.size()>4096 ||
            asset.paths.size()>limits.maximumNodes)
            throw Failure("Invalid compound shape or merge limits");
        std::size_t storedCommands=0;
        for (const auto& path:asset.paths) {
            if (path.commands.size()>limits.maximumSegments-storedCommands)
                throw Failure("Shape input exceeds its command budget");
            storedCommands+=path.commands.size();
        }
        std::size_t commands=0;
        for (const auto& node:asset.shape->nodes) if (node.kind==ShapeExpressionKind::Path) {
            if (node.first>=asset.paths.size() || asset.paths[node.first].commands.size()>limits.maximumSegments-commands)
                throw Failure("Shape input exceeds its command budget");
            commands+=asset.paths[node.first].commands.size();
        }
        if (!validateShapeExpression(asset).empty()) throw Failure("Invalid compound shape or merge limits");
        const auto scale=std::max(1.,std::ceil(16./limits.curveTolerance));
        if (!std::isfinite(scale) || scale>1e14) throw Failure("Shape tolerance exceeds the supported precision grid");
        Context context{limits,scale};
        const auto& expression=*asset.shape;
        std::function<clip::Paths64(std::uint32_t,AffineTransform)> evaluate;
        evaluate=[&](std::uint32_t index,AffineTransform transform)->clip::Paths64 {
            const auto& node=expression.nodes[index];
            if (node.kind==ShapeExpressionKind::Path) return context.path(asset.paths[node.first],transform);
            if (node.kind==ShapeExpressionKind::Transform) return evaluate(node.first,compose(transform,node.transform));
            auto first=evaluate(node.first,transform),second=evaluate(node.second,transform);
            return context.overlay(first,second,node.kind);
        };
        auto result=evaluate(expression.root,{});
        if (result.empty()) throw Failure("Shape merge produced an empty region");
        VectorPath path;path.fill=SolidPaint{expression.color};
        for (const auto& ring:result) {
            if (ring.size()<3 || ring.size()>=limits.maximumSegments ||
                path.commands.size()>limits.maximumSegments-ring.size()-1)
                throw Failure("Merged shape exceeds its output budget");
            path.commands.emplace_back(MoveTo{{double(ring.front().x)/scale,double(ring.front().y)/scale}});
            for (std::size_t i=1;i<ring.size();++i)
                path.commands.emplace_back(LineTo{{double(ring[i].x)/scale,double(ring[i].y)/scale}});
            path.commands.emplace_back(ClosePath{});
        }
        VectorAsset output{asset.id,asset.viewport,{std::move(path)}};
        return {std::move(output),{}};
    } catch (const std::bad_alloc&) {return {{},"Insufficient memory to merge shape components"};}
      catch (const std::exception& error) {return {{},error.what()};}
      catch (...) {return {{},"Cannot merge shape components"};}
}
} // namespace iiSharedCanvas
