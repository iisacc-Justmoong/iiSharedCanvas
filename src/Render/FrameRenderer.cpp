#include "Render/FrameRenderDispatch_p.hpp"
#include "Render/FrameRenderer.h"
#include "Document/CanvasSampling.h"
#include "Document/CanvasAffine_p.hpp"
#include "Document/LinkedAssetResolver.h"
#include "Bitmap/BitmapProcessing.h"
#include "Bitmap/TiledMask.h"
#include "Render/LayerStyleEvaluator.h"

#include "Validation/Validation.h"

#include <Layer/DrawingSurface.h>
#include <Layer/Layer.h>
#include <Layer/LayerStack.h>
#include <Render/Compositor.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <iterator>
#include <functional>
#include <limits>
#include <map>
#include <numeric>
#include <new>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <unordered_set>
#include <vector>

namespace iiSharedCanvas {

namespace {

constexpr int CoverageAxisSamples = 4;
constexpr int CoverageSampleCount = CoverageAxisSamples * CoverageAxisSamples;
constexpr int MaximumCurveSegments = 1024;

struct Contour {
    std::vector<Point> points;
    bool closed = false;
};

struct Bounds {
    double left = std::numeric_limits<double>::infinity();
    double top = std::numeric_limits<double>::infinity();
    double right = -std::numeric_limits<double>::infinity();
    double bottom = -std::numeric_limits<double>::infinity();

    void include(Point point) noexcept
    {
        left = std::min(left, point.x);
        top = std::min(top, point.y);
        right = std::max(right, point.x);
        bottom = std::max(bottom, point.y);
    }

    [[nodiscard]] bool valid() const noexcept
    {
        return left <= right && top <= bottom;
    }
};

std::size_t pixelIndex(int width, int x, int y) noexcept
{
    return static_cast<std::size_t>(y) * static_cast<std::size_t>(width)
        + static_cast<std::size_t>(x);
}

constexpr std::int64_t OverlayTileSide = BitmapPreviewTileSide;
struct OverlayCoordinate {
    std::int64_t column = 0, row = 0;
    friend bool operator==(const OverlayCoordinate &, const OverlayCoordinate &) = default;
};
struct OverlayCoordinateHash {
    std::size_t operator()(OverlayCoordinate key) const noexcept {
        const auto x = std::hash<std::int64_t>{}(key.column);
        const auto y = std::hash<std::int64_t>{}(key.row);
        return x ^ (y + std::size_t(0x9e3779b9U) + (x << 6) + (x >> 2));
    }
};
std::int64_t floorDivide(std::int64_t value, std::int64_t divisor) noexcept {
    const auto quotient = value / divisor;
    return quotient - (value % divisor < 0 ? 1 : 0);
}
struct OverlayAsset {
    std::unordered_map<OverlayCoordinate, std::span<const std::uint32_t>, OverlayCoordinateHash> tiles;
    [[nodiscard]] std::optional<std::uint32_t> pixel(std::int64_t x, std::int64_t y) const noexcept {
        const OverlayCoordinate key{floorDivide(x, OverlayTileSide), floorDivide(y, OverlayTileSide)};
        const auto found = tiles.find(key);
        if (found == tiles.end()) return std::nullopt;
        const auto localX = x - key.column * OverlayTileSide;
        const auto localY = y - key.row * OverlayTileSide;
        return found->second[std::size_t(localY * OverlayTileSide + localX)];
    }
    void apply(RasterLayer &raster) const {
        for (const auto &[key, pixels] : tiles) {
            const auto originX = key.column * OverlayTileSide, originY = key.row * OverlayTileSide;
            const auto left = std::max<std::int64_t>(0, originX);
            const auto top = std::max<std::int64_t>(0, originY);
            const auto right = std::min<std::int64_t>(raster.width, originX + OverlayTileSide);
            const auto bottom = std::min<std::int64_t>(raster.height, originY + OverlayTileSide);
            if (right <= left || bottom <= top) continue;
            for (auto y = top; y < bottom; ++y)
                std::copy_n(pixels.begin() + std::size_t((y - originY) * OverlayTileSide + left - originX),
                            std::size_t(right - left),
                            raster.pixels.begin() + std::size_t(y * raster.width + left));
        }
    }
};
struct PreparedOverlays {
    struct Key {
        const Asset *asset=nullptr;
        std::string_view layer;
        bool operator==(const Key&) const = default;
    };
    struct Hash {
        std::size_t operator()(const Key &key) const noexcept {
            return std::hash<const Asset*>{}(key.asset) ^ (std::hash<std::string_view>{}(key.layer)<<1);
        }
    };
    std::unordered_map<Key,OverlayAsset,Hash> assets;
    bool prepare(const Document &document, std::span<const FrameBitmapOverlay> overlays) {
        for (const auto &overlay : overlays) {
            const auto asset = std::find_if(document.assets.begin(), document.assets.end(),
                [&](const Asset &entry) { return assetId(entry) == overlay.assetId; });
            if (asset == document.assets.end() ||
                (!std::holds_alternative<RasterAsset>(*asset) && !std::holds_alternative<ChunkedRasterAsset>(*asset) &&
                 !std::holds_alternative<VideoAsset>(*asset)))
                return false;
            if (std::holds_alternative<VideoAsset>(*asset)) {
                if (overlay.layerId.empty()) return false;
                const auto *layer=findLayer(document,std::string(overlay.layerId));
                const auto *video=layer ? std::get_if<VideoLayer>(layer) : nullptr;
                const auto *source=video ? std::get_if<StaticSource>(&video->source) : nullptr;
                if (!source || source->assetId!=overlay.assetId) return false;
            }
            auto [entry, inserted] = assets.try_emplace(Key{&*asset,overlay.layerId});
            if (!inserted) return false;
            for (const auto &tile : overlay.tiles) {
                if (tile.bounds.width != OverlayTileSide || tile.bounds.height != OverlayTileSide ||
                    tile.bounds.origin.x % OverlayTileSide != 0 || tile.bounds.origin.y % OverlayTileSide != 0 ||
                    tile.pixels.size() != std::size_t(OverlayTileSide * OverlayTileSide)) return false;
                const OverlayCoordinate key{tile.bounds.origin.x / OverlayTileSide,
                                            tile.bounds.origin.y / OverlayTileSide};
                if (!entry->second.tiles.emplace(key, tile.pixels).second) return false;
            }
        }
        return true;
    }
    [[nodiscard]] const OverlayAsset *get(const Asset *asset,std::string_view layer={}) const noexcept {
        if (!layer.empty()) {
            const auto scoped=assets.find(Key{asset,layer});
            if (scoped!=assets.end()) return &scoped->second;
        }
        const auto found = assets.find(Key{asset,{}});
        return found == assets.end() ? nullptr : &found->second;
    }
};
struct RasterSource {
    const RasterLayer *base = nullptr;
    int width = 0, height = 0;
    const OverlayAsset *overlay = nullptr;
    std::int64_t originX = 0, originY = 0;
    [[nodiscard]] std::uint32_t pixel(int x, int y) const noexcept {
        if (overlay) {
            const auto replacement = overlay->pixel(originX + x, originY + y);
            if (replacement) return *replacement;
        }
        return base ? base->pixels[pixelIndex(width, x, y)] : 0;
    }
};

double squaredDistance(Point first, Point second) noexcept
{
    const double dx = second.x - first.x;
    const double dy = second.y - first.y;
    return dx * dx + dy * dy;
}

double distance(Point first, Point second) noexcept
{
    return std::sqrt(squaredDistance(first, second));
}

int curveSegmentCount(double controlPolygonLength) noexcept
{
    if (!std::isfinite(controlPolygonLength)
        || controlPolygonLength >= static_cast<double>(MaximumCurveSegments) * 0.5) {
        return MaximumCurveSegments;
    }
    return std::clamp(static_cast<int>(std::ceil(controlPolygonLength * 2.0)),
                      1,
                      MaximumCurveSegments);
}

int floorToExtent(double value, int extent) noexcept
{
    if (value <= 0.0) {
        return 0;
    }
    if (value >= static_cast<double>(extent)) {
        return extent;
    }
    return static_cast<int>(std::floor(value));
}

int ceilToExtent(double value, int extent) noexcept
{
    if (value <= 0.0) {
        return 0;
    }
    if (value >= static_cast<double>(extent)) {
        return extent;
    }
    return static_cast<int>(std::ceil(value));
}

Point quadraticPoint(Point start, Point control, Point end, double t) noexcept
{
    const double oneMinusT = 1.0 - t;
    return {
        oneMinusT * oneMinusT * start.x
            + 2.0 * oneMinusT * t * control.x
            + t * t * end.x,
        oneMinusT * oneMinusT * start.y
            + 2.0 * oneMinusT * t * control.y
            + t * t * end.y,
    };
}

Point cubicPoint(Point start, Point control1, Point control2, Point end, double t) noexcept
{
    const double oneMinusT = 1.0 - t;
    const double oneMinusTSquared = oneMinusT * oneMinusT;
    const double tSquared = t * t;
    return {
        oneMinusTSquared * oneMinusT * start.x
            + 3.0 * oneMinusTSquared * t * control1.x
            + 3.0 * oneMinusT * tSquared * control2.x
            + tSquared * t * end.x,
        oneMinusTSquared * oneMinusT * start.y
            + 3.0 * oneMinusTSquared * t * control1.y
            + 3.0 * oneMinusT * tSquared * control2.y
            + tSquared * t * end.y,
    };
}

std::vector<Contour> flattenPath(const VectorPath &path)
{
    std::vector<Contour> contours;
    Point current{};
    bool hasCurrent = false;

    for (const PathCommand &command : path.commands) {
        std::visit([&](const auto &value) {
            using Command = std::decay_t<decltype(value)>;
            if constexpr (std::is_same_v<Command, MoveTo>) {
                contours.push_back({{value.point}, false});
                current = value.point;
                hasCurrent = true;
            } else if constexpr (std::is_same_v<Command, LineTo>) {
                if (hasCurrent && !contours.empty()) {
                    contours.back().points.push_back(value.point);
                    current = value.point;
                }
            } else if constexpr (std::is_same_v<Command, QuadraticTo>) {
                if (!hasCurrent || contours.empty()) {
                    return;
                }
                const int segments = curveSegmentCount(distance(current, value.control)
                                                       + distance(value.control, value.end));
                const Point start = current;
                for (int segment = 1; segment <= segments; ++segment) {
                    const double t = static_cast<double>(segment) / static_cast<double>(segments);
                    contours.back().points.push_back(quadraticPoint(start, value.control, value.end, t));
                }
                current = value.end;
            } else if constexpr (std::is_same_v<Command, CubicTo>) {
                if (!hasCurrent || contours.empty()) {
                    return;
                }
                const int segments = curveSegmentCount(distance(current, value.control1)
                                                       + distance(value.control1, value.control2)
                                                       + distance(value.control2, value.end));
                const Point start = current;
                for (int segment = 1; segment <= segments; ++segment) {
                    const double t = static_cast<double>(segment) / static_cast<double>(segments);
                    contours.back().points.push_back(cubicPoint(start,
                                                                value.control1,
                                                                value.control2,
                                                                value.end,
                                                                t));
                }
                current = value.end;
            } else if constexpr (std::is_same_v<Command, ClosePath>) {
                if (hasCurrent && !contours.empty()) {
                    contours.back().closed = true;
                    current = contours.back().points.front();
                }
            }
        }, command);
    }
    return contours;
}

Bounds contourBounds(const std::vector<Contour> &contours) noexcept
{
    Bounds bounds;
    for (const Contour &contour : contours) {
        for (Point point : contour.points) {
            bounds.include(point);
        }
    }
    return bounds;
}

bool insideEvenOddFill(const std::vector<Contour> &contours, Point point) noexcept
{
    bool inside = false;
    for (const Contour &contour : contours) {
        if (contour.points.size() < 3) {
            continue;
        }
        for (std::size_t index = 0; index < contour.points.size(); ++index) {
            const Point first = contour.points[index];
            const Point second = contour.points[(index + 1) % contour.points.size()];
            const bool crossesY = (first.y > point.y) != (second.y > point.y);
            if (!crossesY) {
                continue;
            }
            const double crossingX = first.x
                + (point.y - first.y) * (second.x - first.x) / (second.y - first.y);
            if (point.x < crossingX) {
                inside = !inside;
            }
        }
    }
    return inside;
}

double squaredDistanceToSegment(Point point, Point start, Point end) noexcept
{
    const double segmentX = end.x - start.x;
    const double segmentY = end.y - start.y;
    const double lengthSquared = segmentX * segmentX + segmentY * segmentY;
    if (lengthSquared <= std::numeric_limits<double>::epsilon()) {
        return squaredDistance(point, start);
    }

    const double projection = std::clamp(((point.x - start.x) * segmentX
                                          + (point.y - start.y) * segmentY)
                                             / lengthSquared,
                                         0.0,
                                         1.0);
    return squaredDistance(point,
                           {start.x + projection * segmentX,
                            start.y + projection * segmentY});
}

bool insideStroke(const std::vector<Contour> &contours, Point point, double radius) noexcept
{
    const double radiusSquared = radius * radius;
    for (const Contour &contour : contours) {
        if (contour.points.size() < 2) {
            continue;
        }
        for (std::size_t index = 1; index < contour.points.size(); ++index) {
            if (squaredDistanceToSegment(point,
                                         contour.points[index - 1],
                                         contour.points[index]) <= radiusSquared) {
                return true;
            }
        }
        if (contour.closed
            && squaredDistanceToSegment(point,
                                        contour.points.back(),
                                        contour.points.front()) <= radiusSquared) {
            return true;
        }
    }
    return false;
}

double channel(std::uint32_t argb, unsigned shift) noexcept
{
    return static_cast<double>((argb >> shift) & 0xffU) / 255.0;
}

std::uint8_t byteFromUnit(double value) noexcept
{
    return static_cast<std::uint8_t>(std::clamp(
        static_cast<int>(std::lround(std::clamp(value, 0.0, 1.0) * 255.0)),
        0,
        255));
}

std::uint32_t sourceOver(std::uint32_t sourceArgb,
                         std::uint32_t destinationArgb,
                         double coverage) noexcept
{
    const double sourceAlpha = channel(sourceArgb, 24U) * std::clamp(coverage, 0.0, 1.0);
    const double destinationAlpha = channel(destinationArgb, 24U);
    const double outputAlpha = sourceAlpha + destinationAlpha * (1.0 - sourceAlpha);
    if (outputAlpha <= 0.0) {
        return 0x00000000U;
    }

    const auto outputChannel = [&](unsigned shift) {
        return (channel(sourceArgb, shift) * sourceAlpha
                + channel(destinationArgb, shift) * destinationAlpha * (1.0 - sourceAlpha))
            / outputAlpha;
    };
    return (static_cast<std::uint32_t>(byteFromUnit(outputAlpha)) << 24U)
        | (static_cast<std::uint32_t>(byteFromUnit(outputChannel(16U))) << 16U)
        | (static_cast<std::uint32_t>(byteFromUnit(outputChannel(8U))) << 8U)
        | static_cast<std::uint32_t>(byteFromUnit(outputChannel(0U)));
}

template <typename Predicate>
void paintCoverage(RasterLayer &target,
                   Bounds bounds,
                   std::uint32_t argb,
                   Predicate &&covered)
{
    if (!bounds.valid()) {
        return;
    }

    const int left = floorToExtent(bounds.left, target.width);
    const int top = floorToExtent(bounds.top, target.height);
    const int right = ceilToExtent(bounds.right, target.width);
    const int bottom = ceilToExtent(bounds.bottom, target.height);

    for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right; ++x) {
            int sampleCoverage = 0;
            for (int sampleY = 0; sampleY < CoverageAxisSamples; ++sampleY) {
                for (int sampleX = 0; sampleX < CoverageAxisSamples; ++sampleX) {
                    const Point sample{
                        static_cast<double>(x)
                            + (static_cast<double>(sampleX) + 0.5) / CoverageAxisSamples,
                        static_cast<double>(y)
                            + (static_cast<double>(sampleY) + 0.5) / CoverageAxisSamples,
                    };
                    sampleCoverage += covered(sample) ? 1 : 0;
                }
            }
            if (sampleCoverage == 0) {
                continue;
            }
            const std::size_t index = pixelIndex(target.width, x, y);
            target.pixels[index] = sourceOver(argb,
                                               target.pixels[index],
                                               static_cast<double>(sampleCoverage)
                                                   / CoverageSampleCount);
        }
    }
}

Point inverseTransformPoint(const AffineTransform &transform,
                            Point output) noexcept
{
    const double determinant = transform.m11 * transform.m22
        - transform.m21 * transform.m12;
    const double translatedX = output.x - transform.translationX;
    const double translatedY = output.y - transform.translationY;
    return {
        (translatedX * transform.m22 - translatedY * transform.m21) / determinant,
        (-translatedX * transform.m12 + translatedY * transform.m11) / determinant,
    };
}

Bounds transformBounds(Bounds source,
                       const AffineTransform &transform) noexcept
{
    Bounds result;
    if (!source.valid()) {
        return result;
    }
    const std::array<Point, 4> corners{
        Point{source.left, source.top},
        Point{source.right, source.top},
        Point{source.left, source.bottom},
        Point{source.right, source.bottom},
    };
    for (Point corner : corners) {
        const DocumentPoint transformed = transformPoint(
            transform, {corner.x, corner.y});
        result.include({transformed.x, transformed.y});
    }
    return result;
}

// A single solid rectangle on pixel boundaries has full coverage in every
// included pixel. Its output over the initially empty tile is the fill color.
bool fillAlignedRectangle(RasterLayer &target, const VectorPath &path,
                          const AffineTransform &transform, bool opaqueMask)
{
    if (!path.fill || path.stroke || path.commands.size() != 5 ||
        transform.m12 != 0 || transform.m21 != 0 ||
        !std::holds_alternative<ClosePath>(path.commands.back())) return false;
    const auto *start = std::get_if<MoveTo>(&path.commands[0]);
    const auto *first = std::get_if<LineTo>(&path.commands[1]);
    const auto *opposite = std::get_if<LineTo>(&path.commands[2]);
    const auto *last = std::get_if<LineTo>(&path.commands[3]);
    if (!start || !first || !opposite || !last) return false;
    const auto [a, b, c, d] = std::array{start->point, first->point, opposite->point, last->point};
    const bool horizontalFirst = a.y == b.y && b.x == c.x && c.y == d.y && d.x == a.x;
    const bool verticalFirst = a.x == b.x && b.y == c.y && c.x == d.x && d.y == a.y;
    if ((!horizontalFirst && !verticalFirst) || a.x == c.x || a.y == c.y) return false;

    const auto begin = transformPoint(transform, {a.x, a.y});
    const auto end = transformPoint(transform, {c.x, c.y});
    const auto aligned = [](double coordinate) {
        return std::isfinite(coordinate) && std::trunc(coordinate) == coordinate;
    };
    if (!aligned(begin.x) || !aligned(begin.y) || !aligned(end.x) || !aligned(end.y)) return false;

    const auto argb = opaqueMask ? 0xffffffffU : path.fill->argb;
    if (argb >> 24) {
        const int left = floorToExtent(std::min(begin.x, end.x), target.width);
        const int top = floorToExtent(std::min(begin.y, end.y), target.height);
        const int right = ceilToExtent(std::max(begin.x, end.x), target.width);
        const int bottom = ceilToExtent(std::max(begin.y, end.y), target.height);
        if (left >= right) return true;
        for (int y = top; y < bottom; ++y)
            std::fill_n(target.pixels.data() + pixelIndex(target.width, left, y), right - left, argb);
    }
    return true;
}

RasterLayer rasterizeVector(const VectorAsset &asset,
                            const AffineTransform &transform,
                            int outputWidth,
                            int outputHeight,
                            bool opaqueMask = false)
{
    RasterLayer result = makeRasterLayer(outputWidth, outputHeight, 0x00000000U);
    const double determinant = transform.m11 * transform.m22
        - transform.m21 * transform.m12;
    if (std::abs(determinant) <= std::numeric_limits<double>::epsilon()) {
        return result;
    }
    // Compound paths retain their exact symbolic operands; only this preview
    // converts curves to the renderer's existing finite sampling geometry.
    if (asset.shape) {
        std::vector<std::vector<Contour>> contours;
        contours.reserve(asset.paths.size());
        for (const auto &path:asset.paths) contours.push_back(flattenPath(path));
        const auto evaluate=[&](const auto &self,std::uint32_t index,Point point)->bool {
            const auto &node=asset.shape->nodes[index];
            switch (node.kind) {
            case ShapeExpressionKind::Path: return insideEvenOddFill(contours[node.first],point);
            case ShapeExpressionKind::Transform: {
                const auto &t=node.transform; const double det=t.m11*t.m22-t.m21*t.m12;
                if (!std::isfinite(det) || det==0) return false;
                const auto local=inverseTransformPoint(t,point);
                return std::isfinite(local.x) && std::isfinite(local.y) && self(self,node.first,local);
            }
            case ShapeExpressionKind::Union: return self(self,node.first,point) || self(self,node.second,point);
            case ShapeExpressionKind::Subtract: return self(self,node.first,point) && !self(self,node.second,point);
            case ShapeExpressionKind::Intersect: return self(self,node.first,point) && self(self,node.second,point);
            case ShapeExpressionKind::ExclusiveOr: return self(self,node.first,point)!=self(self,node.second,point);
            }
            return false;
        };
        paintCoverage(result,{0,0,double(outputWidth),double(outputHeight)},
            opaqueMask ? 0xffffffffU : asset.shape->color,[&](Point point) {
                const auto local=inverseTransformPoint(transform,point);
                return std::isfinite(local.x) && std::isfinite(local.y) && evaluate(evaluate,asset.shape->root,local);
            });
        return result;
    }
    if (asset.paths.size() == 1 && fillAlignedRectangle(result, asset.paths.front(), transform, opaqueMask))
        return result;

    for (const VectorPath &path : asset.paths) {
        const std::vector<Contour> contours = flattenPath(path);
        const Bounds sourceBounds = contourBounds(contours);
        if (path.fill) {
            paintCoverage(result,
                          transformBounds(sourceBounds, transform),
                          opaqueMask ? 0xffffffffU : path.fill->argb,
                          [&](Point point) {
                              return insideEvenOddFill(
                                  contours, inverseTransformPoint(transform, point));
                          });
        }
        if (path.stroke) {
            const double radius = path.stroke->width * 0.5;
            Bounds strokeBounds = sourceBounds;
            strokeBounds.left -= radius;
            strokeBounds.top -= radius;
            strokeBounds.right += radius;
            strokeBounds.bottom += radius;
            paintCoverage(result,
                          transformBounds(strokeBounds, transform),
                          opaqueMask ? 0xffffffffU : path.stroke->paint.argb,
                          [&](Point point) {
                              return insideStroke(
                                  contours,
                                  inverseTransformPoint(transform, point),
                                  radius);
                          });
        }
    }
    return result;
}

struct FilteredPixel {
    double alpha = 0.0;
    std::array<double, 3> color{};
    void add(std::uint32_t pixel, double weight) noexcept {
        const double coverage = static_cast<double>(pixel >> 24) * weight;
        alpha += coverage;
        for (int channel = 0; channel < 3; ++channel)
            color[channel] += ((pixel >> (16 - channel * 8)) & 255U) * coverage;
    }
    std::uint32_t argb(double weight = 1.0) const noexcept {
        if (alpha <= 0.0 || weight <= 0.0) return 0;
        const auto a = static_cast<std::uint32_t>(std::clamp(std::lround(alpha / weight), 0L, 255L));
        if (!a) return 0;
        std::uint32_t pixel = a << 24;
        for (int channel = 0; channel < 3; ++channel)
            pixel |= static_cast<std::uint32_t>(std::clamp(std::lround(color[channel] / alpha), 0L, 255L))
                << (16 - channel * 8);
        return pixel;
    }
};

std::uint32_t bilinearPixel(const RasterSource &source, double x, double y) noexcept
{
    if (x < 0.0 || y < 0.0 || x >= source.width || y >= source.height) return 0;
    x = std::clamp(x - 0.5, 0.0, static_cast<double>(source.width - 1));
    y = std::clamp(y - 0.5, 0.0, static_cast<double>(source.height - 1));
    const int left = static_cast<int>(std::floor(x)), top = static_cast<int>(std::floor(y));
    const int right = std::min(left + 1, source.width - 1), bottom = std::min(top + 1, source.height - 1);
    const double dx = x - left, dy = y - top;
    FilteredPixel pixel;
    pixel.add(source.pixel(left, top), (1 - dx) * (1 - dy));
    pixel.add(source.pixel(right, top), dx * (1 - dy));
    pixel.add(source.pixel(left, bottom), (1 - dx) * dy);
    pixel.add(source.pixel(right, bottom), dx * dy);
    return pixel.argb();
}

std::uint32_t areaPixel(const RasterSource &source, double x, double y, double width, double height) noexcept
{
    const double left = x - width * 0.5, right = x + width * 0.5;
    const double top = y - height * 0.5, bottom = y + height * 0.5;
    FilteredPixel pixel;
    for (int row = floorToExtent(top, source.height); row < ceilToExtent(bottom, source.height); ++row) {
        const double wy = std::max(0.0, std::min(bottom, row + 1.0) - std::max(top, double(row)));
        for (int column = floorToExtent(left, source.width); column < ceilToExtent(right, source.width); ++column) {
            const double wx = std::max(0.0, std::min(right, column + 1.0) - std::max(left, double(column)));
            pixel.add(source.pixel(column, row), wx * wy);
        }
    }
    return pixel.argb(width * height);
}

RasterLayer transformedRaster(const RasterSource &source,
                              const AffineTransform &transform,
                              int outputWidth,
                              int outputHeight,
                              RasterSampling sampling)
{
    RasterLayer result = makeRasterLayer(outputWidth, outputHeight, 0x00000000U);
    const double determinant = transform.m11 * transform.m22 - transform.m21 * transform.m12;
    if (std::abs(determinant) <= std::numeric_limits<double>::epsilon()) {
        return result;
    }

    const std::array<DocumentPoint, 4> corners{
        transformPoint(transform, {0.0, 0.0}),
        transformPoint(transform, {static_cast<double>(source.width), 0.0}),
        transformPoint(transform, {0.0, static_cast<double>(source.height)}),
        transformPoint(transform,
                       {static_cast<double>(source.width), static_cast<double>(source.height)}),
    };
    Bounds bounds;
    for (DocumentPoint corner : corners) {
        bounds.include({corner.x, corner.y});
    }

    const int left = floorToExtent(bounds.left, outputWidth);
    const int top = floorToExtent(bounds.top, outputHeight);
    const int right = ceilToExtent(bounds.right, outputWidth);
    const int bottom = ceilToExtent(bounds.bottom, outputHeight);
    if (left >= right || top >= bottom) return result;

    // At unit scale with integer offsets, each destination center coincides
    // with one source center. Smooth sampling only canonicalizes zero alpha.
    if (transform.m11 == 1 && transform.m22 == 1 && transform.m12 == 0 && transform.m21 == 0 &&
        std::trunc(transform.translationX) == transform.translationX &&
        std::trunc(transform.translationY) == transform.translationY) {
        const int sourceLeft = static_cast<int>(left - transform.translationX);
        const int sourceTop = static_cast<int>(top - transform.translationY);
        const int width = right - left;
        const auto canonical = [](std::uint32_t pixel) { return pixel >> 24 ? pixel : 0U; };
        for (int y = top; y < bottom; ++y) {
            const int sourceY = sourceTop + y - top;
            auto *row = result.pixels.data() + pixelIndex(outputWidth, left, y);
            if (source.base && !source.overlay) {
                const auto *first = source.base->pixels.data() + pixelIndex(source.width, sourceLeft, sourceY);
                if (sampling == RasterSampling::Smooth) std::transform(first, first + width, row, canonical);
                else std::copy_n(first, width, row);
            } else {
                for (int x = 0; x < width; ++x) {
                    const auto pixel = source.pixel(sourceLeft + x, sourceY);
                    row[x] = sampling == RasterSampling::Smooth ? canonical(pixel) : pixel;
                }
            }
        }
        return result;
    }

    const double footprintX = std::hypot(transform.m22, transform.m12) / std::abs(determinant);
    const double footprintY = std::hypot(transform.m21, transform.m11) / std::abs(determinant);
    const bool axisAligned = std::abs(transform.m12) < 1e-12 && std::abs(transform.m21) < 1e-12;

    for (int y = top; y < bottom; ++y) {
        for (int x = left; x < right; ++x) {
            const double translatedX = static_cast<double>(x) + 0.5 - transform.translationX;
            const double translatedY = static_cast<double>(y) + 0.5 - transform.translationY;
            const double sourceX = (translatedX * transform.m22 - translatedY * transform.m21)
                / determinant;
            const double sourceY = (-translatedX * transform.m12 + translatedY * transform.m11)
                / determinant;
            if (sampling == RasterSampling::Smooth) {
                std::uint32_t pixel = 0;
                if (axisAligned && (footprintX > 1.0 || footprintY > 1.0)) {
                    pixel = areaPixel(source, sourceX, sourceY, footprintX, footprintY);
                } else if (footprintX <= 1.0 && footprintY <= 1.0) {
                    pixel = bilinearPixel(source, sourceX, sourceY);
                } else {
                    // Bounded stratified integration for rotated/sheared minification.
                    const int nx = static_cast<int>(std::clamp(std::ceil(footprintX), 1.0, 16.0));
                    const int ny = static_cast<int>(std::clamp(std::ceil(footprintY), 1.0, 16.0));
                    FilteredPixel filtered;
                    for (int sy = 0; sy < ny; ++sy) for (int sx = 0; sx < nx; ++sx) {
                        const double dx = (sx + 0.5) / nx - 0.5, dy = (sy + 0.5) / ny - 0.5;
                        filtered.add(bilinearPixel(source,
                            sourceX + (dx * transform.m22 - dy * transform.m21) / determinant,
                            sourceY + (-dx * transform.m12 + dy * transform.m11) / determinant), 1.0);
                    }
                    pixel = filtered.argb(nx * ny);
                }
                result.pixels[pixelIndex(outputWidth, x, y)] = pixel;
                continue;
            }
            if (sourceX < 0.0 || sourceY < 0.0
                || sourceX >= source.width || sourceY >= source.height) {
                continue;
            }
            const int nearestX = static_cast<int>(std::floor(sourceX));
            const int nearestY = static_cast<int>(std::floor(sourceY));
            result.pixels[pixelIndex(outputWidth, x, y)] =
                source.pixel(nearestX, nearestY);
        }
    }
    return result;
}

Bounds transformedBounds(const RasterSource &source,
                         const AffineTransform &transform) noexcept
{
    const std::array<DocumentPoint, 4> corners{
        transformPoint(transform, {0.0, 0.0}),
        transformPoint(transform, {static_cast<double>(source.width), 0.0}),
        transformPoint(transform, {0.0, static_cast<double>(source.height)}),
        transformPoint(transform,
                       {static_cast<double>(source.width), static_cast<double>(source.height)}),
    };
    Bounds bounds;
    for (DocumentPoint corner : corners) {
        bounds.include({corner.x, corner.y});
    }
    return bounds;
}

bool intersectsOutput(const RasterSource &source,
                      const AffineTransform &transform,
                      int outputWidth,
                      int outputHeight) noexcept
{
    const Bounds bounds = transformedBounds(source, transform);
    return bounds.valid()
        && bounds.right > 0.0 && bounds.bottom > 0.0
        && bounds.left < outputWidth && bounds.top < outputHeight;
}

FrameRenderResult errorResult(FrameRenderStatus status, std::string message)
{
    FrameRenderResult result;
    result.status = status;
    result.message = std::move(message);
    return result;
}

bool regionContainedByDocument(const Document &document,
                               CanvasRegion region) noexcept
{
    if (region.extent.width <= 0 || region.extent.height <= 0) {
        return false;
    }
    const CanvasRegion available = documentViewRegion(document);
    const std::int64_t requestedRight = static_cast<std::int64_t>(region.origin.x)
        + region.extent.width;
    const std::int64_t requestedBottom = static_cast<std::int64_t>(region.origin.y)
        + region.extent.height;
    if(document.canvasMode==CanvasMode::Infinite)
        return requestedRight<=std::numeric_limits<std::int32_t>::max()
            &&requestedBottom<=std::numeric_limits<std::int32_t>::max();
    const std::int64_t availableRight = static_cast<std::int64_t>(available.origin.x)
        + available.extent.width;
    const std::int64_t availableBottom = static_cast<std::int64_t>(available.origin.y)
        + available.extent.height;
    return region.origin.x >= available.origin.x
        && region.origin.y >= available.origin.y
        && requestedRight <= availableRight
        && requestedBottom <= availableBottom;
}

bool validOutputExtent(CanvasExtent extent) noexcept
{
    if (extent.width <= 0 || extent.height <= 0) {
        return false;
    }
    const std::uint64_t pixelCount = static_cast<std::uint64_t>(extent.width)
        * static_cast<std::uint64_t>(extent.height);
    return pixelCount <= std::numeric_limits<std::size_t>::max()
        / sizeof(std::uint32_t);
}

bool sameRegion(CanvasRegion first, CanvasRegion second) noexcept
{
    return first.origin.x == second.origin.x
        && first.origin.y == second.origin.y
        && first.extent.width == second.extent.width
        && first.extent.height == second.extent.height;
}

bool validRequests(const Document &document,
                   const std::vector<FrameRenderTileRequest> &requests) noexcept
{
    return std::all_of(requests.begin(), requests.end(), [&](const auto &request) {
        return regionContainedByDocument(document, request.region)
            && validOutputExtent(request.outputExtent)
            && (request.sampling == RasterSampling::Nearest || request.sampling == RasterSampling::Smooth);
    });
}

double artboardCoverage(CanvasRegion clip, const FrameRenderTileRequest &request, int x, int y)
{
    const double dx = double(request.region.extent.width) / request.outputExtent.width;
    const double dy = double(request.region.extent.height) / request.outputExtent.height;
    const double left = request.region.origin.x + x * dx;
    const double top = request.region.origin.y + y * dy;
    const double right = double(clip.origin.x) + clip.extent.width;
    const double bottom = double(clip.origin.y) + clip.extent.height;
    return std::clamp((std::min(left + dx, right) - std::max(left, double(clip.origin.x))) / dx, 0.0, 1.0)
        * std::clamp((std::min(top + dy, bottom) - std::max(top, double(clip.origin.y))) / dy, 0.0, 1.0);
}

void clipToArtboard(RasterLayer &pixels, const Artboard &board, const FrameRenderTileRequest &request)
{
    for (int y = 0; y < pixels.height; ++y) for (int x = 0; x < pixels.width; ++x) {
        auto &pixel = pixels.pixels[pixelIndex(pixels.width, x, y)];
        double coverage=0;
        if (!board.geometry) coverage=artboardCoverage(board.region,request,x,y);
        else {
            // Fixed sample grid gives stable edge antialiasing in output pixel space.
            constexpr int grid=4;
            for (int sy=0;sy<grid;++sy) for (int sx=0;sx<grid;++sx) {
                const Point world{request.region.origin.x+(x+(sx+0.5)/grid)*request.region.extent.width/request.outputExtent.width,
                                  request.region.origin.y+(y+(sy+0.5)/grid)*request.region.extent.height/request.outputExtent.height};
                const auto local=inverseTransformPoint(board.geometry->transform,world);
                if (local.x>=0 && local.y>=0 && local.x<board.geometry->extent.width && local.y<board.geometry->extent.height)
                    coverage+=1.0/(grid*grid);
            }
        }
        const auto alpha = std::uint32_t(std::lround((pixel >> 24) * coverage));
        pixel = alpha ? ((pixel & 0x00ffffffU) | (alpha << 24)) : 0;
    }
}

constexpr int MaskTileSide = 64;
constexpr std::size_t MaskTileCacheCapacity = 32;

struct PreparedMask;
struct MaskTile {
    std::size_t maskId = 0;
    std::int64_t column = 0, row = 0;
    int width = 0, height = 0;
    std::uint64_t lastUse = 0;
    std::vector<double> coverage;
};
struct MaskTileCache {
    std::vector<MaskTile> tiles;
    std::uint64_t clock = 0;
    // Ordinary rendering is unbounded here; callers requesting mask coverage
    // may set a limit. Only cache misses do convolution work.
    std::uint64_t work = 0, maximumWork = std::numeric_limits<std::uint64_t>::max();
    double sample(const PreparedMask &mask, std::int64_t x, std::int64_t y);
};
struct MaskWorkLimit final {};
struct PreparedMask {
    const RasterLayer *raster = nullptr;
    const NativeMaskCoverage *native = nullptr;
    const VectorAsset *vector = nullptr;
    const OverlayAsset *overlay = nullptr;
    MaskTileCache *cache = nullptr;
    std::size_t cacheId = 0;
    int contentWidth = 0, contentHeight = 0, padding = 0;
    std::int64_t width = 0, height = 0;
    MaskChannel channel = MaskChannel::Luminance;
    std::vector<double> kernel;
    double outside = 1, density = 1;
    bool inverted = false;
    AffineTransform transform;
};

double coverageOfPixel(std::uint32_t pixel, MaskChannel channel) noexcept
{
    double value = double(pixel >> 24) / 255;
    if (channel == MaskChannel::Luminance) {
        const auto red = (pixel >> 16) & 255U;
        const auto green = (pixel >> 8) & 255U;
        const auto blue = pixel & 255U;
        // Equal components are an exact neutral coverage; avoid rounding white
        // just below one when the floating luminance weights are summed.
        const double luminance = red == green && green == blue
            ? double(red) / 255.0
            : (0.2126 * red + 0.7152 * green + 0.0722 * blue) / 255.0;
        value *= luminance;
    }
    return value;
}

// Active stroke overlays are ordinary preview pixels and take precedence at
// their edited positions. Otherwise a luminance mask reads its retained
// high-depth sample before feathering, interpolation and density are applied.
double rasterMaskCoverage(const PreparedMask &mask,int x,int y) noexcept
{
    if (mask.overlay) {
        const auto replacement=mask.overlay->pixel(x,y);
        if (replacement) return coverageOfPixel(*replacement,mask.channel);
    }
    if (mask.native && mask.channel==MaskChannel::Luminance) {
        const auto sample=nativeMaskCoverageAt(*mask.native,pixelIndex(mask.raster->width,x,y));
        if (sample) return *sample*double(mask.raster->pixels[pixelIndex(mask.raster->width,x,y)]>>24)/255.;
    }
    return coverageOfPixel(mask.raster->pixels[pixelIndex(mask.raster->width,x,y)],mask.channel);
}

// Build exactly the native-space samples needed by one mask tile. The
// intermediate rows include the Gaussian halo, and samples beyond the old
// padded domain remain the explicit outside coverage at both passes.
MaskTile buildMaskTile(const PreparedMask &p, std::int64_t column, std::int64_t row)
{
    const std::int64_t left=column*MaskTileSide, top=row*MaskTileSide;
    const int width=static_cast<int>(std::min<std::int64_t>(MaskTileSide,p.width-left));
    const int height=static_cast<int>(std::min<std::int64_t>(MaskTileSide,p.height-top));
    MaskTile tile; tile.maskId=p.cacheId; tile.column=column; tile.row=row;
    tile.width=width; tile.height=height;
    tile.coverage.resize(std::size_t(width)*height);

    // A vector mask is rasterized only over this tile's contributing source
    // rectangle. Integer translation preserves the original 4x4 coverage grid.
    const auto sourceLeft=std::clamp<std::int64_t>(left-2LL*p.padding,0,p.contentWidth);
    const auto sourceTop=std::clamp<std::int64_t>(top-2LL*p.padding,0,p.contentHeight);
    const auto sourceRight=std::clamp<std::int64_t>(left+width,0,p.contentWidth);
    const auto sourceBottom=std::clamp<std::int64_t>(top+height,0,p.contentHeight);
    RasterLayer vectorPixels;
    if (p.vector && sourceRight>sourceLeft && sourceBottom>sourceTop) {
        AffineTransform translate;
        translate.translationX=-static_cast<double>(sourceLeft);
        translate.translationY=-static_cast<double>(sourceTop);
        vectorPixels=rasterizeVector(*p.vector,translate,static_cast<int>(sourceRight-sourceLeft),
                                     static_cast<int>(sourceBottom-sourceTop),true);
    }
    const auto source=[&](std::int64_t x,std::int64_t y) {
        x-=p.padding; y-=p.padding;
        if (x<0 || y<0 || x>=p.contentWidth || y>=p.contentHeight) return p.outside;
        if (p.raster)
            return rasterMaskCoverage(p,static_cast<int>(x),static_cast<int>(y));
        return coverageOfPixel(vectorPixels.pixels[pixelIndex(vectorPixels.width,static_cast<int>(x-sourceLeft),static_cast<int>(y-sourceTop))],p.channel);
    };
    if (!p.padding) {
        for (int y=0;y<height;++y) for (int x=0;x<width;++x)
            tile.coverage[pixelIndex(width,x,y)]=source(left+x,top+y);
        return tile;
    }
    const auto firstRow=std::max<std::int64_t>(0,top-p.padding);
    const auto afterRow=std::min<std::int64_t>(p.height,top+height+p.padding);
    std::vector<double> horizontal(std::size_t(width)*std::size_t(afterRow-firstRow));
    for (auto y=firstRow;y<afterRow;++y) for (int x=0;x<width;++x) {
        double value=0;
        for (int i=-p.padding;i<=p.padding;++i) {
            const auto sx=left+x+i;
            value+=p.kernel[std::size_t(i+p.padding)]*(sx<0 || sx>=p.width?p.outside:source(sx,y));
        }
        horizontal[std::size_t(y-firstRow)*width+x]=value;
    }
    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
        double value=0;
        for (int i=-p.padding;i<=p.padding;++i) {
            const auto sy=top+y+i;
            value+=p.kernel[std::size_t(i+p.padding)]*(sy<0 || sy>=p.height?p.outside:
                horizontal[std::size_t(sy-firstRow)*width+x]);
        }
        tile.coverage[pixelIndex(width,x,y)]=value;
    }
    return tile;
}

double MaskTileCache::sample(const PreparedMask &mask, std::int64_t x, std::int64_t y)
{
    const auto column=x/MaskTileSide, row=y/MaskTileSide;
    auto entry=std::find_if(tiles.begin(),tiles.end(),[&](const MaskTile &t) {
        return t.maskId==mask.cacheId && t.column==column && t.row==row;
    });
    if (entry==tiles.end()) {
        const auto left=column*MaskTileSide,top=row*MaskTileSide;
        const auto width=std::uint64_t(std::min<std::int64_t>(MaskTileSide,mask.width-left));
        const auto height=std::uint64_t(std::min<std::int64_t>(MaskTileSide,mask.height-top));
        const auto first=std::max<std::int64_t>(0,top-mask.padding);
        const auto after=std::min<std::int64_t>(mask.height,top+std::int64_t(height)+mask.padding);
        const auto rows=std::uint64_t(after-first);
        const auto kernel=std::uint64_t(2*mask.padding+1);
        // The horizontal and vertical passes dominate the actual tile work;
        // unfeathered vector tiles additionally cost one coverage sample.
        const auto units=mask.padding ? width*(rows+height)*kernel : width*height;
        if (units>maximumWork-work) throw MaskWorkLimit{};
        work+=units;
        auto next=buildMaskTile(mask,column,row);
        if (tiles.size()<MaskTileCacheCapacity) {
            tiles.push_back(std::move(next)); entry=std::prev(tiles.end());
        } else {
            entry=std::min_element(tiles.begin(),tiles.end(),[](const MaskTile &a,const MaskTile &b) {
                return a.lastUse<b.lastUse;
            });
            *entry=std::move(next);
        }
    }
    if (++clock==0) { for (auto &tile:tiles) tile.lastUse=0; ++clock; }
    entry->lastUse=clock;
    return entry->coverage[pixelIndex(entry->width,static_cast<int>(x-column*MaskTileSide),
                                      static_cast<int>(y-row*MaskTileSide))];
}

AffineTransform concatenate(AffineTransform a, AffineTransform b)
{
    return {a.m11*b.m11 + a.m21*b.m12, a.m12*b.m11 + a.m22*b.m12,
        a.m11*b.m21 + a.m21*b.m22, a.m12*b.m21 + a.m22*b.m22,
        a.m11*b.translationX + a.m21*b.translationY + a.translationX,
        a.m12*b.translationX + a.m22*b.translationY + a.translationY};
}

std::optional<PreparedMask> prepareMask(const Document &document, const std::optional<LayerMask> &mask,
                                      const LayerProperties &properties, const LayerSample &sampled,
                                      MaskTileCache &cache, std::size_t cacheId,
                                      const PreparedOverlays *overlays)
{
    if (!mask || !mask->enabled) return std::nullopt;
    PreparedMask p;
    p.outside = mask->outsideCoverage; p.density = mask->density; p.inverted = mask->inverted;
    p.transform = mask->linkedToLayer ? concatenate(sampled.transform, mask->transform) : mask->transform;
    if (!mask->linkedToLayer && properties.artboardId) {
        const auto &board = *findArtboard(document, *properties.artboardId);
        if (board.geometry) p.transform=concatenate(board.geometry->transform,p.transform);
        else { p.transform.translationX += board.region.origin.x; p.transform.translationY += board.region.origin.y; }
    }
    const auto *asset = findAsset(document, mask->assetId);
    if (const auto *bitmap = std::get_if<RasterAsset>(asset)) {
        p.raster=&bitmap->pixels; p.contentWidth=p.raster->width; p.contentHeight=p.raster->height;
        p.native=bitmap->nativeMask.get();
        p.overlay=overlays ? overlays->get(asset,properties.id) : nullptr;
    } else {
        p.vector=&std::get<VectorAsset>(*asset);
        p.contentWidth=p.vector->viewport.width; p.contentHeight=p.vector->viewport.height;
    }
    p.cache=&cache; p.cacheId=cacheId; p.channel=mask->channel;
    p.padding = static_cast<int>(std::ceil(mask->featherRadius * 3));
    p.width = std::int64_t(p.contentWidth)+2LL*p.padding;
    p.height = std::int64_t(p.contentHeight)+2LL*p.padding;
    if (mask->featherRadius > 0) {
        p.kernel.resize(std::size_t(2*p.padding+1)); double total = 0;
        for (int i = -p.padding; i <= p.padding; ++i) {
            const auto weight = std::exp(-0.5 * (double(i)/mask->featherRadius) * (double(i)/mask->featherRadius));
            p.kernel[std::size_t(i+p.padding)] = weight; total += weight;
        }
        for (auto &weight : p.kernel) weight /= total;
    }
    return p;
}

// A group has no single layer transform. Its immutable vector asset travels
// with the detached batch and its descriptor maps directly to document space.
PreparedMask prepareGroupVectorMask(const LayerMask &mask,const VectorAsset &vector,MaskTileCache &cache)
{
    PreparedMask p;
    p.outside=mask.outsideCoverage;p.density=mask.density;p.inverted=mask.inverted;
    p.transform=mask.transform;p.vector=&vector;p.contentWidth=vector.viewport.width;
    p.contentHeight=vector.viewport.height;p.cache=&cache;p.channel=mask.channel;
    p.padding=static_cast<int>(std::ceil(mask.featherRadius*3));
    p.width=std::int64_t(p.contentWidth)+2LL*p.padding;
    p.height=std::int64_t(p.contentHeight)+2LL*p.padding;
    if (mask.featherRadius>0) {
        p.kernel.resize(std::size_t(2*p.padding+1));double total=0;
        for (int i=-p.padding;i<=p.padding;++i) {
            const auto weight=std::exp(-0.5*(double(i)/mask.featherRadius)*(double(i)/mask.featherRadius));
            p.kernel[std::size_t(i+p.padding)]=weight;total+=weight;
        }
        for (auto &weight:p.kernel) weight/=total;
    }
    return p;
}

double maskSample(const PreparedMask &p, double wx, double wy, RasterSampling sampling)
{
    const auto &t = p.transform;
    const auto determinant = t.m11*t.m22 - t.m12*t.m21;
    double value = p.outside;
    if (std::isfinite(determinant) && determinant != 0) {
        const double dx = wx-t.translationX, dy = wy-t.translationY;
        const double sx = (t.m22*dx-t.m21*dy)/determinant + p.padding;
        const double sy = (t.m11*dy-t.m12*dx)/determinant + p.padding;
        const auto at = [&](double x, double y) {
            if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x >= p.width || y >= p.height) return p.outside;
            const auto ix=static_cast<std::int64_t>(x), iy=static_cast<std::int64_t>(y);
            if (p.raster && !p.padding)
                return rasterMaskCoverage(p,static_cast<int>(ix),static_cast<int>(iy));
            return p.cache->sample(p,ix,iy);
        };
        if (!std::isfinite(sx) || !std::isfinite(sy)) value=p.outside;
        else if (sampling == RasterSampling::Nearest) value = at(std::floor(sx), std::floor(sy));
        else {
            const double x = std::floor(sx-0.5), y = std::floor(sy-0.5);
            const double fx = sx-0.5-x, fy = sy-0.5-y;
            value = (at(x,y)*(1-fx) + at(x+1,y)*fx)*(1-fy)
                + (at(x,y+1)*(1-fx) + at(x+1,y+1)*fx)*fy;
        }
    }
    if (p.inverted) value = 1-value;
    return std::clamp(1-p.density+p.density*value, 0.0, 1.0);
}

double maskCoverage(const std::optional<PreparedMask> &mask, const FrameRenderTileRequest &request, int x, int y)
{
    if (!mask) return 1;
    const double dx = double(request.region.extent.width)/request.outputExtent.width;
    const double dy = double(request.region.extent.height)/request.outputExtent.height;
    const int samples = request.sampling == RasterSampling::Smooth ? 4 : 1;
    double value = 0;
    for (int iy = 0; iy < samples; ++iy) for (int ix = 0; ix < samples; ++ix)
        value += maskSample(*mask, request.region.origin.x+(x+(ix+0.5)/samples)*dx,
            request.region.origin.y+(y+(iy+0.5)/samples)*dy, request.sampling);
    return value/(samples*samples);
}

// Group coverage is immutable; its retained transform maps original coverage
// coordinates into the document. Sampling uses the inverse without mutating it.
// Smooth sampling follows the same four-by-four integration used by layer
// masks; values outside the represented domain are zero before inversion.
double groupMaskCoverage(const LayerGroupMask &mask, const FrameRenderTileRequest &request, int x, int y)
{
    const auto at = [&](double px, double py) {
        if (!std::isfinite(px) || !std::isfinite(py) ||
            px < std::numeric_limits<std::int32_t>::min() || px > std::numeric_limits<std::int32_t>::max() ||
            py < std::numeric_limits<std::int32_t>::min() || py > std::numeric_limits<std::int32_t>::max()) return 0.0;
        return double(mask.coverage->coverage(static_cast<std::int32_t>(px),static_cast<std::int32_t>(py)))/255.0;
    };
    const auto sample = [&](double wx, double wy) {
        const auto point=inverseTransformPoint(mask.transform,{wx,wy});
        wx=point.x;wy=point.y;
        if (request.sampling == RasterSampling::Nearest) return at(std::floor(wx),std::floor(wy));
        const double sx=std::floor(wx-.5), sy=std::floor(wy-.5), dx=wx-.5-sx, dy=wy-.5-sy;
        return (at(sx,sy)*(1-dx)+at(sx+1,sy)*dx)*(1-dy) +
               (at(sx,sy+1)*(1-dx)+at(sx+1,sy+1)*dx)*dy;
    };
    const double dx=double(request.region.extent.width)/request.outputExtent.width;
    const double dy=double(request.region.extent.height)/request.outputExtent.height;
    const int samples=request.sampling==RasterSampling::Smooth ? 4 : 1;
    double value=0;
    for (int sy=0;sy<samples;++sy) for (int sx=0;sx<samples;++sx)
        value+=sample(request.region.origin.x+(x+(sx+.5)/samples)*dx,
                      request.region.origin.y+(y+(sy+.5)/samples)*dy);
    value/=samples*samples;
    if (mask.inverted) value=1-value;
    return std::clamp(1-mask.density+mask.density*value,0.0,1.0);
}

RasterProcessResult filterLayer(const RasterLayer &original, const std::vector<LayerFilter> &filters)
{
    auto current = original;
    for (const auto &filter : filters) {
        if (!filter.enabled || filter.opacity == 0) continue;
        auto processed = std::visit([&](const auto &operation) {
            if constexpr (std::is_same_v<std::decay_t<decltype(operation)>, RasterEffect>) return effectRaster(current,operation);
            else return adjustRaster(current,operation);
        }, filter.operation);
        if (!processed.ok()) return processed;
        for (std::size_t i = 0; i < current.pixels.size(); ++i) {
            const auto alpha = current.pixels[i] & 0xff000000U;
            const auto color = compositeRasterPixel(processed.pixels.pixels[i] | 0xff000000U,
                current.pixels[i] | 0xff000000U, filter.blendMode, filter.opacity, static_cast<std::uint32_t>(i));
            current.pixels[i] = alpha ? alpha | (color & 0x00ffffffU) : 0;
        }
    }
    return {std::move(current), {}};
}

// Compose equal-sized, unmasked tiles whose coverage is in the source alpha.
void compositeNormalTile(RasterLayer &destination, const RasterLayer &source)
{
    std::transform(source.pixels.begin(), source.pixels.end(), destination.pixels.begin(),
                   destination.pixels.begin(), [](std::uint32_t pixel, std::uint32_t backdrop) {
                       return compositeRasterPixel(pixel, backdrop, RasterBlendMode::SourceOver);
                   });
}

FrameRenderResult renderLayerRegion(const Document &document,
                                    const Asset &asset,
                                    const LayerSample &properties,
                                    CanvasRegion region,
                                    CanvasExtent outputExtent,
                                    const RasterLayer *videoFrame,
                                    RasterSampling sampling,
                                    const OverlayAsset *overlay)
{
    ::LayerStack layerPieces;
    const bool streamChunks = overlay && !videoFrame && std::holds_alternative<ChunkedRasterAsset>(asset);
    RasterLayer streamed;
    if (streamChunks) streamed = makeRasterLayer(outputExtent.width, outputExtent.height, 0x00000000U);
    std::optional<RasterLayer> singlePiece;

    const double scaleX = static_cast<double>(outputExtent.width)
        / static_cast<double>(region.extent.width);
    const double scaleY = static_cast<double>(outputExtent.height)
        / static_cast<double>(region.extent.height);
    const auto outputTransform = [&](AffineTransform transform) {
        transform.translationX -= region.origin.x;
        transform.translationY -= region.origin.y;
        transform.m11 *= scaleX;
        transform.m21 *= scaleX;
        transform.translationX *= scaleX;
        transform.m12 *= scaleY;
        transform.m22 *= scaleY;
        transform.translationY *= scaleY;
        return transform;
    };
    const auto appendOutputPiece = [&](RasterLayer pixels) {
        if (streamChunks) {
            // All pieces are visible SourceOver layers at unit opacity.
            // Compose them in the same canonical chunk order without keeping
            // one output-sized surface alive for every visible chunk.
            compositeNormalTile(streamed, pixels);
            return;
        }
        const auto appendLayer = [&](RasterLayer piece) {
            ::Layer engineLayer;
            engineLayer.surface = drawingSurfaceFromRasterLayer(std::move(piece));
            engineLayer.metadata.visible = true;
            engineLayer.metadata.opacity = 1.0;
            engineLayer.metadata.blendMode = RasterBlendMode::SourceOver;
            layerPieces.layers.push_back(std::move(engineLayer));
        };
        if (!singlePiece && layerPieces.layers.empty()) {
            singlePiece = std::move(pixels);
            return;
        }
        if (singlePiece) {
            appendLayer(std::move(*singlePiece));
            singlePiece.reset();
        }
        appendLayer(std::move(pixels));
    };
    const auto appendSource = [&](const RasterSource &source, AffineTransform transform) {
        transform = outputTransform(transform);
        if (!intersectsOutput(source, transform,
                              outputExtent.width, outputExtent.height)) {
            return;
        }
        appendOutputPiece(transformedRaster(source,
                                            transform,
                                            outputExtent.width,
                                            outputExtent.height, sampling));
    };
    const auto appendRasterLayer = [&](const RasterLayer &source, AffineTransform transform,
                                       const OverlayAsset *replacement = nullptr,
                                       std::int64_t originX = 0, std::int64_t originY = 0) {
        appendSource({&source, source.width, source.height, replacement, originX, originY}, transform);
    };

    if (videoFrame) {
        appendRasterLayer(*videoFrame, properties.transform, overlay);
    } else if (const auto *raster = std::get_if<RasterAsset>(&asset)) {
        appendRasterLayer(raster->pixels, properties.transform, overlay);
    } else if (const auto *mlsd = std::get_if<MlsdAsset>(&asset)) {
        appendOutputPiece(rasterizeVector(mlsdVectorPreview(*mlsd), outputTransform(properties.transform),
            outputExtent.width, outputExtent.height));
    } else if (const auto *canny = std::get_if<CannyAsset>(&asset)) {
        appendRasterLayer(cannyRasterPreview(*canny, canny->mask.size()), properties.transform);
    } else if (const auto *scribble = std::get_if<ScribbleAsset>(&asset)) {
        appendRasterLayer(scribbleRasterPreview(*scribble, scribble->mask.size()), properties.transform);
    } else if (const auto *lineArt = std::get_if<LineArtAsset>(&asset)) {
        appendRasterLayer(lineArtRasterPreview(*lineArt, lineArt->coverage.size()), properties.transform);
    } else if (const auto *normalMap = std::get_if<NormalMapAsset>(&asset)) {
        appendRasterLayer(normalMapRasterPreview(*normalMap, {NormalMapChannelOrder::Xyz, false, normalMap->samples.size()}), properties.transform);
    } else if (const auto *shuffle = std::get_if<ShuffleAsset>(&asset)) {
        appendRasterLayer(shuffleRasterPreview(*shuffle, shuffle->colors.size()), properties.transform);
    } else if (const auto *tile = std::get_if<TileAsset>(&asset)) {
        appendRasterLayer(tileRasterPreview(*tile, tile->colors.size()), properties.transform);
    } else if (const auto *reference = std::get_if<ReferenceAsset>(&asset)) {
        appendRasterLayer(referenceRasterPreview(*reference, reference->colors.size()), properties.transform);
    } else if (const auto *depth = std::get_if<DepthAsset>(&asset)) {
        appendRasterLayer(depthRasterPreview(*depth, depth->values.size()), properties.transform);
    } else if (const auto *pose = std::get_if<PoseAsset>(&asset)) {
        appendOutputPiece(rasterizeVector(poseVectorPreview(*pose), outputTransform(properties.transform),
            outputExtent.width, outputExtent.height));
    } else if (const auto *vector = std::get_if<VectorAsset>(&asset)) {
        appendOutputPiece(rasterizeVector(*vector,
                                          outputTransform(properties.transform),
                                          outputExtent.width,
                                          outputExtent.height));
    } else {
        const auto &chunked = std::get<ChunkedRasterAsset>(asset);
        const std::int32_t chunkSize = document.infiniteCanvas.chunkSize;
        const auto appendChunk = [&](const RasterChunk *chunk, std::int64_t column, std::int64_t row) {
            const auto originX = column * chunkSize, originY = row * chunkSize;
            const double chunkX = static_cast<double>(originX);
            const double chunkY = static_cast<double>(originY);
            AffineTransform transform = properties.transform;
            transform.translationX += transform.m11 * chunkX + transform.m21 * chunkY;
            transform.translationY += transform.m12 * chunkX + transform.m22 * chunkY;
            appendSource({chunk ? &chunk->pixels : nullptr, chunkSize, chunkSize,
                          overlay, originX, originY}, transform);
        };
        if (!overlay) {
            for (const RasterChunk &chunk : chunked.chunks)
                appendChunk(&chunk, chunk.column, chunk.row);
        } else {
            // The persisted chunk order is row-major. Merge preview-only
            // chunks in that order so smooth transformed composition matches
            // the committed document, without allocating a blank chunk image.
            std::map<std::pair<std::int64_t, std::int64_t>, const RasterChunk *> chunks;
            for (const RasterChunk &chunk : chunked.chunks)
                chunks.emplace(std::pair{std::int64_t(chunk.row), std::int64_t(chunk.column)}, &chunk);
            for (const auto &[key, pixels] : overlay->tiles) {
                (void)pixels;
                const auto x = key.column * OverlayTileSide, y = key.row * OverlayTileSide;
                const auto firstColumn = floorDivide(x, chunkSize), lastColumn = floorDivide(x + OverlayTileSide - 1, chunkSize);
                const auto firstRow = floorDivide(y, chunkSize), lastRow = floorDivide(y + OverlayTileSide - 1, chunkSize);
                for (auto row = firstRow; row <= lastRow; ++row)
                    for (auto column = firstColumn; column <= lastColumn; ++column)
                        chunks.try_emplace(std::pair{row, column}, nullptr);
            }
            for (const auto &[key, chunk] : chunks)
                appendChunk(chunk, key.second, key.first);
        }
    }

    FrameRenderResult result;
    result.origin = region.origin;
    if (streamChunks) result.pixels = std::move(streamed);
    else if (singlePiece) {
        // One full-opacity SourceOver piece on transparent has the same
        // channels, except that zero-alpha pixels become canonical zero.
        for (auto &pixel : singlePiece->pixels)
            if ((pixel >> 24) == 0) pixel = 0;
        result.pixels = std::move(*singlePiece);
    } else result.pixels = compositeLayerStack(layerPieces,
                                               outputExtent.width,
                                               outputExtent.height,
                                               0x00000000U);
    return result;
}

FrameLayerTileRenderResult renderValidatedFrameLayerTiles(
    const Document &document,
    FrameIndex frame,
    std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests,
    const PreparedOverlays *overlays = nullptr,
    bool applyStyles = true,
    bool clipArtboard = true)
{
    const iiSharedCanvas::Layer &documentLayer = document.layers[layerIndex];
    const LayerProperties &properties = layerProperties(documentLayer);
    const LayerSample sampled = sampleLayerAt(document, documentLayer, frame);

    FrameLayerTileRenderResult result;
    result.layerIndex = layerIndex;
    result.layerId = properties.id;
    result.role = layerRole(documentLayer);
    result.visible = sampled.visible;
    result.opacity = sampled.opacity;
    result.blendMode = properties.blendMode;
    result.artboardId = properties.artboardId;
    const auto &appearance = properties.appearance;
    result.fillOpacity = appearance.fillOpacity; result.clippedToBelow = appearance.clippedToBelow;
    result.blendClippedAsGroup = appearance.blendClippedAsGroup; result.blendIf = appearance.blendIf;
    if (std::holds_alternative<IpAdapterLayer>(documentLayer)) {
        result.spatial = false;
        return result;
    }
    if (!result.visible) {
        return result;
    }
    const auto &transform = sampled.transform;
    const double determinant = transform.m11 * transform.m22 - transform.m21 * transform.m12;
    if (!std::isfinite(transform.m11) || !std::isfinite(transform.m12)
        || !std::isfinite(transform.m21) || !std::isfinite(transform.m22)
        || !std::isfinite(transform.translationX) || !std::isfinite(transform.translationY)
        || !std::isfinite(determinant)) {
        result.status = FrameRenderStatus::InvalidDocument;
        result.message = "sampled motion transform exceeds finite coordinates";
        return result;
    }

    const Asset *asset = resolveAssetAt(document, documentLayer, frame);
    if (!asset) {
        result.status = FrameRenderStatus::AssetResolutionFailed;
        result.message = "validated layer asset could not be resolved at the requested frame";
        return result;
    }

    const auto *videoLayer = std::get_if<VideoLayer>(&documentLayer);
    const auto *videoFrame = videoLayer ? resolveVideoFrameAt(document, *videoLayer, frame) : nullptr;
    std::optional<FrameRenderResult> linkedFrame;
    std::optional<RasterLayer> procedural;
    auto contentSampled = sampled;
    if (const auto *fill = std::get_if<FillLayerContent>(asset)) {
        if (fill->kind == FillLayerKind::Solid) {
            procedural = makeRasterLayer(fill->extent.width,fill->extent.height,fill->color);
        } else if (fill->kind == FillLayerKind::Pattern) {
            const auto *patternAsset=findAsset(document,fill->patternAssetId);
            const auto *pattern=patternAsset ? std::get_if<RasterAsset>(patternAsset) : nullptr;
            if (!pattern) {
                result.status=FrameRenderStatus::AssetResolutionFailed;
                result.message="fill pattern was not found"; return result;
            }
            procedural=makeRasterLayer(fill->extent.width,fill->extent.height);
            const RasterSource patternSource{&pattern->pixels,pattern->pixels.width,pattern->pixels.height,
                                             overlays ? overlays->get(patternAsset,properties.id) : nullptr};
            const auto wrap=[](double value,int size) {
                double remainder=std::fmod(std::floor(value),double(size));
                if (remainder<0) remainder+=size;
                return static_cast<int>(remainder);
            };
            for (int y=0;y<fill->extent.height;++y) for (int x=0;x<fill->extent.width;++x) {
                const int sx=wrap(x+.5-fill->patternOrigin.x,pattern->pixels.width);
                const int sy=wrap(y+.5-fill->patternOrigin.y,pattern->pixels.height);
                procedural->pixels[pixelIndex(fill->extent.width,x,y)]=patternSource.pixel(sx,sy);
            }
        } else {
            GradientDefinition gradient; gradient.start=fill->start; gradient.end=fill->end;
            gradient.kind=fill->kind==FillLayerKind::LinearGradient ? GradientKind::Linear : GradientKind::Radial;
            gradient.spread=fill->spread==FillGradientSpread::Pad ? GradientSpread::Pad : GradientSpread::Repeat;
            for (const auto &stop:fill->stops) gradient.stops.push_back({stop.position,stop.argb});
            auto made=gradientRaster(fill->extent,gradient);
            if (!made.ok()) { result.status=FrameRenderStatus::AssetResolutionFailed; result.message=std::move(made.error); return result; }
            procedural=std::move(made.pixels);
        }
        videoFrame=&*procedural;
    } else if (const auto *adjustment=std::get_if<AdjustmentLayerContent>(asset)) {
        procedural=makeRasterLayer(adjustment->extent.width,adjustment->extent.height,0xffffffffU);
        videoFrame=&*procedural;
        result.adjustment=adjustment->adjustment;
    }
    if (applyStyles && !appearance.styles.effects.empty()) {
        if (result.adjustment) {
            result.status=FrameRenderStatus::InvalidDocument;
            result.message="adjustment layer styles require backdrop-aware evaluation"; return result;
        }
        // Keep the padded request on exactly the same sampling grid as the
        // original. This preserves the convolution halo at tile boundaries.
        for (const auto &request:requests) {
            const double sx=double(request.outputExtent.width)/request.region.extent.width;
            const double sy=double(request.outputExtent.height)/request.region.extent.height;
            double haloX=0,haloY=0;
            for (const auto &effect:appearance.styles.effects) if (effect.enabled) {
                haloX=std::max(haloX,(3*effect.radius+std::abs(effect.offsetX))*sx+2);
                haloY=std::max(haloY,(3*effect.radius+std::abs(effect.offsetY))*sy+2);
            }
            if (!std::isfinite(haloX) || !std::isfinite(haloY) || haloX>2048 || haloY>2048) {
                result.status=FrameRenderStatus::InvalidRegion; result.message="style halo exceeds evaluation budget"; return result;
            }
            const auto padding=[](int world,int output,double halo) {
                const auto divisor=std::gcd(world,output);
                const std::int64_t outUnit=output/divisor,worldUnit=world/divisor;
                const auto steps=static_cast<std::int64_t>(std::ceil(halo/outUnit));
                return std::pair{steps*worldUnit,steps*outUnit};
            };
            const auto [wx,px]=padding(request.region.extent.width,request.outputExtent.width,haloX);
            const auto [wy,py]=padding(request.region.extent.height,request.outputExtent.height,haloY);
            const std::int64_t x=std::int64_t(request.region.origin.x)-wx,y=std::int64_t(request.region.origin.y)-wy;
            const std::int64_t w=std::int64_t(request.region.extent.width)+2*wx,h=std::int64_t(request.region.extent.height)+2*wy;
            const std::int64_t ow=std::int64_t(request.outputExtent.width)+2*px,oh=std::int64_t(request.outputExtent.height)+2*py;
            if (x<std::numeric_limits<std::int32_t>::min() || y<std::numeric_limits<std::int32_t>::min() ||
                x+w>std::numeric_limits<std::int32_t>::max() || y+h>std::numeric_limits<std::int32_t>::max() ||
                w>std::numeric_limits<std::int32_t>::max() || h>std::numeric_limits<std::int32_t>::max() ||
                ow>16777216 || oh>16777216 || ow*oh>16777216) {
                result.status=FrameRenderStatus::InvalidRegion; result.message="padded style region exceeds evaluation budget"; return result;
            }
            FrameRenderTileRequest padded{{{static_cast<int>(x),static_cast<int>(y)},
                {static_cast<int>(w),static_cast<int>(h)}},{static_cast<int>(ow),static_cast<int>(oh)},request.sampling};
            // The halo source must remain unclipped until its complete style
            // has been evaluated. Clipping it here and again after styling
            // squares fractional artboard-edge coverage.
            auto base=renderValidatedFrameLayerTiles(document,frame,layerIndex,{padded},overlays,false,false);
            if (!base.ok() || base.tiles.empty()) {
                result.status=base.ok()?FrameRenderStatus::AssetResolutionFailed:base.status;
                result.message=base.ok()?"style source did not produce a tile":std::move(base.message); return result;
            }
            auto styled=LayerStyleEvaluator{}(base.tiles[0].pixels,appearance.styles,appearance.fillOpacity,sx,sy);
            if (!styled.ok()) { result.status=FrameRenderStatus::AssetResolutionFailed; result.message=std::move(styled.error); return result; }
            auto cropped=makeRasterLayer(request.outputExtent.width,request.outputExtent.height);
            for (int row=0;row<request.outputExtent.height;++row)
                std::copy_n(styled.pixels.pixels.begin()+(py+row)*ow+px,request.outputExtent.width,
                            cropped.pixels.begin()+std::size_t(row)*request.outputExtent.width);
            if (clipArtboard && properties.artboardId)
                clipToArtboard(cropped,*findArtboard(document,*properties.artboardId),request);
            result.tiles.push_back({request.region,std::move(cropped)});
        }
        result.fillOpacity=1;
        return result;
    }
    if (const auto *linked = std::get_if<LinkedCanvasAsset>(asset)) {
        linkedFrame = LinkedAssetResolver::resolve(*linked);
        if (!linkedFrame->ok()) {
            result.status = FrameRenderStatus::AssetResolutionFailed;
            result.message = linkedFrame->message;
            return result;
        }
        // The child's output raster begins at its document-local origin.
        auto &t = contentSampled.transform;
        t.translationX += t.m11 * linkedFrame->origin.x + t.m21 * linkedFrame->origin.y;
        t.translationY += t.m12 * linkedFrame->origin.x + t.m22 * linkedFrame->origin.y;
        videoFrame = &linkedFrame->pixels;
    }
    const auto *edited=videoLayer ? videoFrameOverrideAt(document,*videoLayer,frame) : nullptr;
    const auto *overlayAsset=edited ? findAsset(document,edited->id) : asset;
    const auto *overlay = overlays ? overlays->get(overlayAsset,properties.id) : nullptr;
    MaskTileCache maskCache;
    std::size_t maskId=0;
    const auto rasterMask = prepareMask(document, appearance.rasterMask, properties, sampled, maskCache, maskId++, overlays);
    const auto vectorMask = prepareMask(document, appearance.vectorMask, properties, sampled, maskCache, maskId++, overlays);
    const auto filterMask = prepareMask(document, appearance.filterMask, properties, sampled, maskCache, maskId++, overlays);
    std::vector<std::pair<MaskCombineMode, std::optional<PreparedMask>>> stack;
    if (appearance.maskStackEnabled) for (const auto &entry : appearance.maskStack) {
        if (entry.mask.enabled) stack.emplace_back(entry.combine, prepareMask(document, entry.mask, properties, sampled, maskCache, maskId++, overlays));
    }
    std::vector<const std::optional<PreparedMask> *> masks{&rasterMask, &vectorMask, &filterMask};
    for (const auto &entry : stack) masks.push_back(&entry.second);
    for (const auto *mask : masks) {
        if (!*mask) continue;
        const auto &t = (*mask)->transform;
        if (!std::isfinite(t.m11) || !std::isfinite(t.m12) || !std::isfinite(t.m21) || !std::isfinite(t.m22)
            || !std::isfinite(t.translationX) || !std::isfinite(t.translationY)
            || !std::isfinite(t.m11*t.m22-t.m12*t.m21)) {
            result.status = FrameRenderStatus::InvalidDocument;
            result.message = "sampled mask transform exceeds finite coordinates"; return result;
        }
    }
    std::optional<RasterLayer> filtered;
    if (std::any_of(appearance.filters.begin(), appearance.filters.end(), [](const LayerFilter &f) { return f.enabled && f.opacity > 0; })) {
        RasterLayer native;
        if (videoFrame) {
            native = *videoFrame;
            if (overlay) overlay->apply(native);
        }
        else if (const auto *raster = std::get_if<RasterAsset>(asset)) {
            native = raster->pixels;
            if (overlay) overlay->apply(native);
        }
        else {
            const auto &vector = std::get<VectorAsset>(*asset);
            native = rasterizeVector(vector, {}, vector.viewport.width, vector.viewport.height);
        }
        auto processed = filterLayer(native, appearance.filters);
        if (!processed.ok()) { result.status = FrameRenderStatus::AssetResolutionFailed; result.message = processed.error; return result; }
        filtered = std::move(processed.pixels);
    }
    result.tiles.reserve(requests.size());
    for (const FrameRenderTileRequest &request : requests) {
        FrameRenderResult tile = renderLayerRegion(document,
                                                   *asset,
                                                   contentSampled,
                                                   request.region,
                                                   request.outputExtent,
                                                   videoFrame, request.sampling, overlay);
        if (filtered) {
            auto processed = renderLayerRegion(document,*asset,contentSampled,request.region,request.outputExtent,&*filtered,request.sampling,nullptr);
            if (filterMask) {
                RasterMask coverage{request.outputExtent,{}}; coverage.alpha.resize(tile.pixels.pixels.size());
                for (int y = 0; y < request.outputExtent.height; ++y) for (int x = 0; x < request.outputExtent.width; ++x)
                    coverage.alpha[pixelIndex(request.outputExtent.width,x,y)] = static_cast<std::uint8_t>(std::lround(255*maskCoverage(filterMask,request,x,y)));
                tile.pixels = blendRaster(tile.pixels,processed.pixels,coverage).pixels;
            } else tile.pixels = std::move(processed.pixels);
        }
        if (rasterMask || vectorMask || !stack.empty()) {
            // Visit each stack operand over a small output block. This retains
            // the bounded shared mask cache even for long ordered stacks,
            // without allocating an output-sized coverage plane.
            constexpr int blockSide=32;
            std::array<double,blockSide*blockSide> stackCoverage;
            for (int top=0;top<request.outputExtent.height;) {
              const int height=std::min(blockSide,request.outputExtent.height-top);
              for (int left=0;left<request.outputExtent.width;) {
                const int width=std::min(blockSide,request.outputExtent.width-left);
                std::fill_n(stackCoverage.begin(),width*height,1.0);
                bool first=true;
                for (const auto &[mode, mask] : stack) {
                    for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
                        const double operand=maskCoverage(mask,request,left+x,top+y);
                        auto &coverage=stackCoverage[std::size_t(y)*width+x];
                        if (first) coverage=mode==MaskCombineMode::Subtract?1-operand:operand;
                        else switch (mode) {
                        case MaskCombineMode::Add: coverage=std::max(coverage,operand); break;
                        case MaskCombineMode::Subtract: coverage*=1-operand; break;
                        case MaskCombineMode::Intersect: coverage*=operand; break;
                        case MaskCombineMode::Replace: coverage=operand; break;
                        }
                    }
                    first=false;
                }
                for (int y=0;y<height;++y) for (int x=0;x<width;++x) {
                    auto &p=tile.pixels.pixels[pixelIndex(request.outputExtent.width,left+x,top+y)];
                    const double coverage=stackCoverage[std::size_t(y)*width+x];
                    const auto alpha=std::uint32_t(std::lround((p>>24)*coverage*
                        maskCoverage(rasterMask,request,left+x,top+y)*maskCoverage(vectorMask,request,left+x,top+y)));
                    p=alpha?(p&0x00ffffffU)|(alpha<<24):0;
                }
                left+=width;
              }
              top+=height;
            }
        }
        if (clipArtboard && properties.artboardId)
            clipToArtboard(tile.pixels, *findArtboard(document, *properties.artboardId), request);
        result.tiles.push_back({request.region, std::move(tile.pixels)});
    }
    return result;
}

FrameLayerBatchRenderResult layerBatchError(
    FrameRenderStatus status,
    std::string message,
    std::vector<FrameRenderTileRequest> requests = {})
{
    FrameLayerBatchRenderResult result;
    result.requests = std::move(requests);
    result.status = status;
    result.message = std::move(message);
    return result;
}

bool validBlendIf(const std::optional<BlendIf> &value)
{
    if (!value) return true;
    const auto range = [](const BlendIfRange &r) {
        return std::isfinite(r.black) && std::isfinite(r.blackFade) && std::isfinite(r.whiteFade) && std::isfinite(r.white)
            && r.black >= 0 && r.black <= r.blackFade && r.blackFade <= r.whiteFade && r.whiteFade <= r.white && r.white <= 1;
    };
    return static_cast<unsigned>(value->channel) <= static_cast<unsigned>(BlendIfChannel::Blue)
        && range(value->source) && range(value->backdrop);
}

double blendIfValue(std::uint32_t p, BlendIfChannel channel)
{
    switch (channel) {
    case BlendIfChannel::Red: return double((p >> 16) & 255)/255;
    case BlendIfChannel::Green: return double((p >> 8) & 255)/255;
    case BlendIfChannel::Blue: return double(p & 255)/255;
    default: return (0.3*((p >> 16) & 255) + 0.59*((p >> 8) & 255) + 0.11*(p & 255))/255;
    }
}

double blendIfCoverage(const std::optional<BlendIf> &value, std::uint32_t source, std::uint32_t backdrop)
{
    if (!value) return 1;
    const auto coverage = [](const BlendIfRange &r, double v) {
        if (v < r.black || v > r.white) return 0.0;
        const double low = r.blackFade > r.black ? std::clamp((v-r.black)/(r.blackFade-r.black),0.0,1.0) : 1;
        const double high = r.white > r.whiteFade ? std::clamp((r.white-v)/(r.white-r.whiteFade),0.0,1.0) : 1;
        return low*high;
    };
    return coverage(value->source,blendIfValue(source,value->channel))
        * coverage(value->backdrop,blendIfValue(backdrop,value->channel));
}

void compositeTile(RasterLayer &destination, const RasterLayer &source,
                   const FrameLayerTileRenderResult &layer, const FrameRenderTileRequest &request,
                   double opacity, bool preserveAlpha = false, const RasterLayer *clip = nullptr)
{
    if (layer.blendMode == RasterBlendMode::SourceOver && opacity == 1.0 &&
        !preserveAlpha && !clip && !layer.blendIf) {
        compositeNormalTile(destination, source);
        return;
    }

    std::uint32_t idHash = 2166136261U;
    for (unsigned char c : layer.layerId) { idHash ^= c; idHash *= 16777619U; }
    const double dx = double(request.region.extent.width)/request.outputExtent.width;
    const double dy = double(request.region.extent.height)/request.outputExtent.height;
    for (int y = 0; y < destination.height; ++y) for (int x = 0; x < destination.width; ++x) {
        const auto index = pixelIndex(destination.width,x,y);
        const auto backdrop = destination.pixels[index];
        if (preserveAlpha && (backdrop >> 24) == 0) continue;
        const auto wx = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(request.region.origin.x+(x+0.5)*dx)));
        const auto wy = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::floor(request.region.origin.y+(y+0.5)*dy)));
        double coverage = opacity * blendIfCoverage(layer.blendIf,source.pixels[index],backdrop);
        if (clip) coverage *= double(clip->pixels[index] >> 24)/255;
        const auto blended = compositeRasterPixel(source.pixels[index],preserveAlpha ? backdrop | 0xff000000U : backdrop,
            layer.blendMode,coverage,idHash ^ (wx*0x9e3779b9U) ^ wy);
        destination.pixels[index] = preserveAlpha ? (backdrop & 0xff000000U) | (blended & 0x00ffffffU) : blended;
    }
}

// Expand each composition request on its original integer sampling grid.
// An ancestor's effects consume the already styled descendant, so their
// halo widths add along a group path rather than merely taking one maximum.
// Finite canvas edges are transparent outside the document; infinite canvas
// requests are limited only by the representable coordinate range.
std::string expandGroupEffectRequests(const Document &document,
    const std::vector<FrameRenderTileRequest> &input,
    std::vector<FrameRenderTileRequest> &expanded,bool &changed)
{
    struct Halo { double x=0,y=0;std::size_t effects=0; };
    std::unordered_map<std::string_view,Halo> cached;
    const auto &tree=document.relations.groups;
    const std::function<Halo(const LayerGroup &)> pathHalo=[&](const LayerGroup &group) {
        if (const auto found=cached.find(group.id);found!=cached.end()) return found->second;
        Halo halo;
        if (!group.parentId.empty()) halo=pathHalo(*tree.find(group.parentId));
        double x=0,y=0;bool active=false;
        for (const auto &effect:group.appearance.styles.effects) if (effect.enabled) {
            active=true;x=std::max(x,3*effect.radius+std::abs(effect.offsetX));
            y=std::max(y,3*effect.radius+std::abs(effect.offsetY));
        }
        if (active) {halo.x+=x;halo.y+=y;++halo.effects;}
        cached.emplace(group.id,halo);return halo;
    };
    for (const auto &group:tree.groups()) (void)pathHalo(group);
    if (std::none_of(cached.begin(),cached.end(),[](const auto &entry) {return entry.second.effects!=0;})) {
        expanded=input;changed=false;return {};
    }
    const auto finite=document.canvasMode!=CanvasMode::Infinite;
    const auto available=documentViewRegion(document);
    const std::int64_t minX=finite ? available.origin.x : std::numeric_limits<std::int32_t>::min();
    const std::int64_t minY=finite ? available.origin.y : std::numeric_limits<std::int32_t>::min();
    const std::int64_t maxX=finite ? std::int64_t(available.origin.x)+available.extent.width : std::numeric_limits<std::int32_t>::max();
    const std::int64_t maxY=finite ? std::int64_t(available.origin.y)+available.extent.height : std::numeric_limits<std::int32_t>::max();
    expanded.clear();expanded.reserve(input.size());changed=false;
    for (const auto &request:input) {
        const double sx=double(request.outputExtent.width)/request.region.extent.width;
        const double sy=double(request.outputExtent.height)/request.region.extent.height;
        double hx=0,hy=0;
        for (const auto &[id,halo]:cached) {
            (void)id;hx=std::max(hx,halo.x*sx+2*halo.effects);
            hy=std::max(hy,halo.y*sy+2*halo.effects);
        }
        if (!std::isfinite(hx) || !std::isfinite(hy) || hx>8192 || hy>8192)
            return "nested group style halo exceeds the evaluation budget";
        const auto axis=[](int world,int output,double halo,std::int64_t before,std::int64_t after) {
            const auto divisor=std::gcd(world,output);
            const std::int64_t worldUnit=world/divisor,outUnit=output/divisor;
            const auto steps=static_cast<std::int64_t>(std::ceil(halo/outUnit));
            const auto a=std::min(steps,before/worldUnit),b=std::min(steps,after/worldUnit);
            return std::array<std::int64_t,4>{a*worldUnit,b*worldUnit,a*outUnit,b*outUnit};
        };
        const auto &r=request.region;
        const auto x=axis(r.extent.width,request.outputExtent.width,hx,
                          std::int64_t(r.origin.x)-minX,maxX-std::int64_t(r.origin.x)-r.extent.width);
        const auto y=axis(r.extent.height,request.outputExtent.height,hy,
                          std::int64_t(r.origin.y)-minY,maxY-std::int64_t(r.origin.y)-r.extent.height);
        const auto width=std::int64_t(r.extent.width)+x[0]+x[1],height=std::int64_t(r.extent.height)+y[0]+y[1];
        const auto outWidth=std::int64_t(request.outputExtent.width)+x[2]+x[3];
        const auto outHeight=std::int64_t(request.outputExtent.height)+y[2]+y[3];
        if (width>std::numeric_limits<std::int32_t>::max() || height>std::numeric_limits<std::int32_t>::max() ||
            outWidth>16777216 || outHeight>16777216 || outWidth*outHeight>16777216)
            return "padded group style region exceeds the evaluation budget";
        changed=changed || x[0] || x[1] || y[0] || y[1];
        expanded.push_back({{{int(std::int64_t(r.origin.x)-x[0]),int(std::int64_t(r.origin.y)-y[0])},
                             {int(width),int(height)}},{int(outWidth),int(outHeight)},request.sampling});
    }
    return {};
}
} // namespace

namespace render_detail {

FrameLayerBatchRenderResult preflightFrameLayerRender(
    const Document &document,
    FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests)
{
    const ValidationResult validation = validate(document);
    if (!validation.ok()) {
        return layerBatchError(FrameRenderStatus::InvalidDocument,
                               validation.issues.front().path + ": "
                                   + validation.issues.front().message,
                               requests);
    }
    if (frame >= document.timeline.frameCount) {
        return layerBatchError(FrameRenderStatus::FrameOutOfRange,
                               "requested frame is outside the document timeline",
                               requests);
    }
    if (!validRequests(document, requests)) {
        return layerBatchError(FrameRenderStatus::InvalidRegion,
                               "render region must be positive, bounded by the document, and have a valid output extent",
                               requests);
    }

    FrameLayerBatchRenderResult result;
    result.requests = requests;
    result.artboards = document.artboards;
    result.groups = document.relations.groups;
    for (const auto &group:result.groups.groups()) if (group.vectorMask) {
        const auto &id=group.vectorMask->assetId;
        if (std::ranges::find(result.groupVectorMaskAssets,id,&VectorAsset::id)!=result.groupVectorMaskAssets.end()) continue;
        const auto *asset=findVectorAsset(document,id);
        if (!asset) return layerBatchError(FrameRenderStatus::AssetResolutionFailed,"group vector mask asset is unavailable",requests);
        result.groupVectorMaskAssets.push_back(*asset);
    }
    result.deferArtboardClipping = true;
    if (!result.groups.groups().empty()) {
        std::vector<FrameRenderTileRequest> expanded;bool changed=false;
        if (auto error=expandGroupEffectRequests(document,requests,expanded,changed); !error.empty())
            return layerBatchError(FrameRenderStatus::InvalidRegion,std::move(error),requests);
        if (changed) {result.outputRequests=requests;result.requests=std::move(expanded);}
    }
    return result;
}

FrameLayerTileRenderResult renderPreflightedFrameLayerTiles(
    const Document &document,
    FrameIndex frame,
    std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests)
{
    return renderValidatedFrameLayerTiles(document, frame, layerIndex, requests, nullptr, true, false);
}

} // namespace render_detail

static FrameMaskCoverageResult renderMaskCoverage(const Document &document,const std::string &layerId,
    FrameIndex frame,std::optional<CanvasRegion> region,std::size_t maximumPixels,std::uint64_t maximumFeatherWork)
{
    const auto failure=[](FrameRenderStatus status,std::string message) {
        FrameMaskCoverageResult result;result.status=status;result.message=std::move(message);return result;
    };
    try {
        if (!validate(document).ok()) return failure(FrameRenderStatus::InvalidDocument,"Invalid mask document");
        if (frame>=document.timeline.frameCount) return failure(FrameRenderStatus::FrameOutOfRange,"Mask frame is out of range");
        const auto *layer=findLayer(document,layerId);
        if (!layer) return failure(FrameRenderStatus::LayerOutOfRange,"Mask layer was not found");
        const auto &properties=layerProperties(*layer);
        if (!properties.appearance.rasterMask) return failure(FrameRenderStatus::AssetResolutionFailed,"Layer has no raster mask");
        const auto *asset=resolveAssetAt(document,*layer,frame);
        const auto *raster=asset ? std::get_if<RasterAsset>(asset) : nullptr;
        const auto *video=std::get_if<VideoLayer>(layer);
        const auto *pixels=video ? resolveVideoFrameAt(document,*video,frame) : raster ? &raster->pixels : nullptr;
        if (!pixels || pixels->width<=0 || pixels->height<=0)
            return failure(FrameRenderStatus::AssetResolutionFailed,"Layer frame has no finite raster");
        const auto extent=region ? region->extent : CanvasExtent{pixels->width,pixels->height};
        if (extent.width<=0 || extent.height<=0 || (region &&
            (std::int64_t(region->origin.x)+extent.width>std::numeric_limits<std::int32_t>::max() ||
             std::int64_t(region->origin.y)+extent.height>std::numeric_limits<std::int32_t>::max())))
            return failure(FrameRenderStatus::InvalidRegion,"Mask coverage region is invalid");
        const auto count=std::uint64_t(extent.width)*std::uint64_t(extent.height);
        const auto padding=std::uint64_t(std::ceil(properties.appearance.rasterMask->featherRadius*3));
        const auto kernel=padding ? 2*padding+1 : 0;
        if (!maximumPixels || !maximumFeatherWork || count>maximumPixels ||
            count>maximumFeatherWork || kernel>maximumFeatherWork-count)
            return failure(FrameRenderStatus::InvalidRegion,"Mask coverage exceeds its pixel or feather-work budget");
        auto mask=*properties.appearance.rasterMask;mask.enabled=true;
        const auto sampled=sampleLayerAt(document,*layer,frame);
        const auto &t=sampled.transform;
        const auto determinant=t.m11*t.m22-t.m12*t.m21;
        if (!std::isfinite(t.m11) || !std::isfinite(t.m12) || !std::isfinite(t.m21) || !std::isfinite(t.m22) ||
            !std::isfinite(t.translationX) || !std::isfinite(t.translationY) || !std::isfinite(determinant) || determinant==0)
            return failure(FrameRenderStatus::InvalidRegion,"Layer mask transform is invalid");
        MaskTileCache cache;cache.maximumWork=maximumFeatherWork-count-kernel;
        const auto prepared=prepareMask(document,mask,properties,sampled,cache,0,nullptr);
        if (!prepared) return failure(FrameRenderStatus::AssetResolutionFailed,"Layer mask could not be prepared");
        FrameMaskCoverageResult result;result.extent=extent;
        result.coverage.resize(static_cast<std::size_t>(count));
        for (int y=0;y<extent.height;++y) for (int x=0;x<extent.width;++x) {
            const auto wx=region ? double(region->origin.x)+x+.5 : t.m11*(x+.5)+t.m21*(y+.5)+t.translationX;
            const auto wy=region ? double(region->origin.y)+y+.5 : t.m12*(x+.5)+t.m22*(y+.5)+t.translationY;
            if (!std::isfinite(wx) || !std::isfinite(wy))
                return failure(FrameRenderStatus::InvalidRegion,"Mask coordinates exceed their finite range");
            result.coverage[pixelIndex(extent.width,x,y)]=maskSample(*prepared,wx,wy,RasterSampling::Nearest);
        }
        result.workUnits=count+kernel+cache.work;
        return result;
    } catch (const MaskWorkLimit &) {return failure(FrameRenderStatus::InvalidRegion,"Mask coverage exceeds its feather-work budget");}
      catch (const std::bad_alloc &) {return failure(FrameRenderStatus::InvalidRegion,"Insufficient memory for mask coverage");}
      catch (const std::exception &) {return failure(FrameRenderStatus::InvalidDocument,"Mask coverage could not be prepared");}
}

FrameMaskCoverageResult renderRasterMaskCoverage(const Document &document,const std::string &layerId,
    FrameIndex frame,std::size_t maximumPixels,std::uint64_t maximumFeatherWork)
{
    return renderMaskCoverage(document,layerId,frame,std::nullopt,maximumPixels,maximumFeatherWork);
}

FrameMaskCoverageResult renderRasterMaskCoverageRegion(const Document &document,const std::string &layerId,
    FrameIndex frame,CanvasRegion region,std::size_t maximumPixels,std::uint64_t maximumFeatherWork)
{
    return renderMaskCoverage(document,layerId,frame,region,maximumPixels,maximumFeatherWork);
}

FrameRenderResult renderFrame(const Document &document, FrameIndex frame)
{
    return renderFrame(document, frame, {});
}

FrameRenderResult renderFrame(const Document &document, FrameIndex frame,
                              std::span<const FrameBitmapOverlay> overlays)
{
    const auto view = documentViewRegion(document);
    FrameTileRenderResult tiles = renderFrameTiles(
        document, frame, {{view, view.extent}}, overlays);
    if (!tiles.ok()) {
        return errorResult(tiles.status, tiles.message);
    }
    FrameRenderResult result;
    result.origin = view.origin;
    result.pixels = std::move(tiles.tiles.front().pixels);
    return result;
}

std::optional<CanvasExtent> displayPixelExtent(CanvasExtent extent,DocumentPixelAspectRatio aspect,
    std::size_t maximumPixels) noexcept
{
    if (extent.width<=0 || extent.height<=0 || !aspect.numerator || !aspect.denominator) return std::nullopt;
    const auto scaled=std::uint64_t(extent.width)*aspect.numerator;
    const auto width=std::max<std::uint64_t>(1,(scaled+aspect.denominator/2)/aspect.denominator);
    if (width>std::uint64_t(std::numeric_limits<std::int32_t>::max()) ||
        width>maximumPixels/std::uint64_t(extent.height)) return std::nullopt;
    return CanvasExtent{static_cast<std::int32_t>(width),extent.height};
}
FrameRenderResult renderDisplayFrame(const Document &document,FrameIndex frame,
    RasterSampling sampling,std::size_t maximumPixels)
{
    const auto view=documentViewRegion(document);
    const auto output=displayPixelExtent(view.extent,document.pixelAspectRatio,maximumPixels);
    if (!output)
        return errorResult(FrameRenderStatus::InvalidRegion,"display extent exceeds its output budget");
    return renderFrameRegion(document,frame,view,*output,sampling);
}

FrameRenderResult renderArtboard(const Document &document, FrameIndex frame, const std::string &id)
{
    const auto *a = findArtboard(document, id);
    return renderArtboard(document, frame, id, a ? a->region.extent : CanvasExtent{});
}

FrameRenderResult renderArtboard(const Document &document, FrameIndex frame, const std::string &id,
                                  CanvasExtent outputExtent, RasterSampling sampling)
{
    const auto *a = findArtboard(document, id);
    return renderArtboardRegion(document, frame, id, a ? a->region : CanvasRegion{}, outputExtent, sampling);
}

FrameRenderResult renderArtboardRegion(const Document &document, FrameIndex frame, const std::string &id,
                                      CanvasRegion region, CanvasExtent outputExtent, RasterSampling sampling)
{
    return renderArtboardRegion(document, frame, id, region, outputExtent, sampling, {});
}

FrameRenderResult renderArtboardRegion(const Document &document, FrameIndex frame, const std::string &id,
                                      CanvasRegion region, CanvasExtent outputExtent, RasterSampling sampling,
                                      std::span<const FrameBitmapOverlay> overlays)
{
    const auto validation = validate(document);
    if (!validation.ok()) return errorResult(FrameRenderStatus::InvalidDocument, validation.issues.front().message);
    const auto *a = findArtboard(document, id);
    if (!a) return errorResult(FrameRenderStatus::ArtboardNotFound, "artboard id was not found");
    if (frame >= document.timeline.frameCount)
        return errorResult(FrameRenderStatus::FrameOutOfRange, "requested frame is outside the document timeline");
    const auto right = [](CanvasRegion r) { return std::int64_t(r.origin.x) + r.extent.width; };
    const auto bottom = [](CanvasRegion r) { return std::int64_t(r.origin.y) + r.extent.height; };
    const std::vector<FrameRenderTileRequest> requests{{region, outputExtent, sampling}};
    if (!validRequests(document, requests) || region.origin.x < a->region.origin.x || region.origin.y < a->region.origin.y
        || right(region) > right(a->region) || bottom(region) > bottom(a->region))
        return errorResult(FrameRenderStatus::InvalidRegion, "render region must be positive, contained by the artboard, and have a valid output extent and sampling policy");
    PreparedOverlays prepared;
    if (!prepared.prepare(document, overlays))
        return errorResult(FrameRenderStatus::InvalidOverlay, "bitmap overlays must reference distinct raster assets and distinct aligned 64x64 tiles");
    FrameLayerBatchRenderResult batch;
    batch=render_detail::preflightFrameLayerRender(document,frame,requests);
    if (!batch.ok()) return errorResult(batch.status,batch.message);
    batch.artboards = {*a};
    batch.layers.reserve(document.layers.size());
    for (std::size_t index = 0; index < document.layers.size(); ++index) {
        if (layerProperties(document.layers[index]).artboardId == id) {
            auto layer = renderValidatedFrameLayerTiles(document, frame, index, batch.requests, &prepared, true, false);
            if (!layer.ok()) return errorResult(layer.status, layer.message);
            batch.layers.push_back(std::move(layer));
        } else {
            FrameLayerTileRenderResult omitted;
            omitted.layerIndex = index; omitted.visible = false;
            batch.layers.push_back(std::move(omitted));
        }
    }
    auto composed = composeFrameLayers(batch);
    if (!composed.ok()) return errorResult(composed.status, composed.message);
    FrameRenderResult result;
    result.origin = region.origin; result.pixels = std::move(composed.tiles.front().pixels);
    return result;
}

FrameRenderResult renderFrameRegion(const Document &document,
                                    FrameIndex frame,
                                    CanvasRegion region,
                                    CanvasExtent outputExtent)
{
    return renderFrameRegion(document, frame, region, outputExtent, RasterSampling::Nearest);
}

FrameRenderResult renderFrameRegion(const Document &document,
                                    FrameIndex frame,
                                    CanvasRegion region,
                                    CanvasExtent outputExtent,
                                    RasterSampling sampling)
{
    return renderFrameRegion(document, frame, region, outputExtent, sampling, {});
}

FrameRenderResult renderFrameRegion(const Document &document, FrameIndex frame, CanvasRegion region,
                                   CanvasExtent outputExtent, RasterSampling sampling,
                                   std::span<const FrameBitmapOverlay> overlays)
{
    FrameTileRenderResult tiles = renderFrameTiles(
        document, frame, {{region, outputExtent, sampling}}, overlays);
    if (!tiles.ok()) {
        return errorResult(tiles.status, tiles.message);
    }
    FrameRenderResult result;
    result.origin = region.origin;
    result.pixels = std::move(tiles.tiles.front().pixels);
    return result;
}

FrameLayerTileRenderResult renderFrameLayerTiles(
    const Document &document,
    FrameIndex frame,
    std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests)
{
    return renderFrameLayerTiles(document, frame, layerIndex, requests, {});
}

FrameLayerTileRenderResult renderFrameLayerTiles(
    const Document &document, FrameIndex frame, std::size_t layerIndex,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays)
{
    const ValidationResult validation = validate(document);
    if (!validation.ok()) {
        FrameLayerTileRenderResult result;
        result.layerIndex = layerIndex;
        result.status = FrameRenderStatus::InvalidDocument;
        result.message = validation.issues.front().path + ": "
            + validation.issues.front().message;
        return result;
    }
    if (frame >= document.timeline.frameCount) {
        FrameLayerTileRenderResult result;
        result.layerIndex = layerIndex;
        result.status = FrameRenderStatus::FrameOutOfRange;
        result.message = "requested frame is outside the document timeline";
        return result;
    }
    if (layerIndex >= document.layers.size()) {
        FrameLayerTileRenderResult result;
        result.layerIndex = layerIndex;
        result.status = FrameRenderStatus::LayerOutOfRange;
        result.message = "requested layer is outside the document layer stack";
        return result;
    }
    if (!validRequests(document, requests)) {
        FrameLayerTileRenderResult result;
        result.layerIndex = layerIndex;
        result.status = FrameRenderStatus::InvalidRegion;
        result.message = "render region must be positive, bounded by the document, and have a valid output extent";
        return result;
    }
    PreparedOverlays prepared;
    if (!prepared.prepare(document, overlays)) {
        FrameLayerTileRenderResult result;
        result.layerIndex = layerIndex;
        result.status = FrameRenderStatus::InvalidOverlay;
        result.message = "bitmap overlays must reference distinct raster assets and distinct aligned 64x64 tiles";
        return result;
    }
    return renderValidatedFrameLayerTiles(document, frame, layerIndex, requests, &prepared);
}

FrameLayerBatchRenderResult renderFrameLayers(
    const Document &document,
    FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests)
{
    return renderFrameLayers(document, frame, requests, {});
}

FrameLayerBatchRenderResult renderFrameLayers(
    const Document &document, FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays)
{
    FrameLayerBatchRenderResult result = render_detail::preflightFrameLayerRender(
        document, frame, requests);
    if (!result.ok()) {
        return result;
    }
    PreparedOverlays prepared;
    if (!prepared.prepare(document, overlays))
        return layerBatchError(FrameRenderStatus::InvalidOverlay,
            "bitmap overlays must reference distinct raster assets and distinct aligned 64x64 tiles", requests);
    result.layers.reserve(document.layers.size());
    for (std::size_t layerIndex = 0; layerIndex < document.layers.size(); ++layerIndex) {
        FrameLayerTileRenderResult layer =
            renderValidatedFrameLayerTiles(document, frame, layerIndex, result.requests, &prepared, true, false);
        if (!layer.ok()) {
            result.status = layer.status;
            result.message = layer.message;
        }
        result.layers.push_back(std::move(layer));
        if (!result.ok()) {
            break;
        }
    }
    return result;
}

static FrameTileRenderResult composeFrameLayersImpl(
    const FrameLayerBatchRenderResult &layers, FrameLayerBatchRenderResult *owned)
{
    if (!layers.ok()) {
        return {{}, layers.status, layers.message};
    }
    if (!layers.outputRequests.empty() && layers.outputRequests.size()!=layers.requests.size())
        return {{},FrameRenderStatus::InvalidRegion,"group effect output requests do not match their padded tiles"};
    for (const auto &group:layers.groups.groups()) {
        if (auto error=validateLayerGroupAppearance(group.appearance); !error.empty())
            return {{},FrameRenderStatus::InvalidDocument,std::move(error)};
        if (group.mode==LayerGroupMode::PassThrough && group.appearance!=LayerGroupAppearance{})
            return {{},FrameRenderStatus::InvalidDocument,"pass-through group cannot carry isolated appearance"};
    }

    std::unordered_set<std::string> artboardIds;
    for (const auto &a : layers.artboards) {
        if (a.id.empty() || !artboardIds.insert(a.id).second
            || a.region.extent.width <= 0 || a.region.extent.height <= 0
            || std::int64_t(a.region.origin.x) + a.region.extent.width > std::numeric_limits<std::int32_t>::max()
            || std::int64_t(a.region.origin.y) + a.region.extent.height > std::numeric_limits<std::int32_t>::max())
            return {{}, FrameRenderStatus::InvalidDocument, "artboard composition metadata is invalid"};
        if (a.geometry) {
            const auto bounds=canvas_affine_detail::bounds({{},a.geometry->extent},a.geometry->transform);
            if (!bounds || bounds->origin.x<a.region.origin.x || bounds->origin.y<a.region.origin.y ||
                std::int64_t(bounds->origin.x)+bounds->extent.width>std::int64_t(a.region.origin.x)+a.region.extent.width ||
                std::int64_t(bounds->origin.y)+bounds->extent.height>std::int64_t(a.region.origin.y)+a.region.extent.height)
                return {{},FrameRenderStatus::InvalidDocument,"oriented artboard composition metadata is invalid"};
        }
    }

    std::unordered_set<std::string> clippingBases;
    std::unordered_map<std::string,bool> adjustmentBases;
    for (const auto &layer : layers.layers) {
        if (!std::isfinite(layer.opacity) || layer.opacity < 0 || layer.opacity > 1
            || !std::isfinite(layer.fillOpacity) || layer.fillOpacity < 0 || layer.fillOpacity > 1
            || layer.blendMode == RasterBlendMode::DestinationOut
            || static_cast<unsigned>(layer.blendMode) > static_cast<unsigned>(RasterBlendMode::Dissolve)
            || !validBlendIf(layer.blendIf) ||
            (layer.adjustment && (!validateColorAdjustment(*layer.adjustment).empty() || layer.clippedToBelow ||
                                  layer.blendMode!=RasterBlendMode::SourceOver || layer.blendIf)))
            return {{}, FrameRenderStatus::InvalidDocument, "layer composition parameters are invalid"};
        if (layer.role == LayerRole::Artwork) {
            const auto scope = (layer.artboardId ? "artboard:" + *layer.artboardId : "world:")
                + "\n" + std::string(layers.groups.groupOf(layer.layerId));
            if (layer.clippedToBelow && !clippingBases.contains(scope))
                return {{}, FrameRenderStatus::InvalidDocument, "clipped layer has no base in its composition"};
            if (layer.clippedToBelow && adjustmentBases[scope])
                return {{}, FrameRenderStatus::InvalidDocument, "adjustment layers cannot be clipping bases"};
            if (!layer.clippedToBelow) { clippingBases.insert(scope); adjustmentBases[scope]=layer.adjustment.has_value(); }
        }
        if (layer.artboardId && std::none_of(layers.artboards.begin(), layers.artboards.end(),
            [&](const Artboard &a) { return a.id == *layer.artboardId; }))
            return {{}, FrameRenderStatus::InvalidDocument, "layer composition references a missing artboard"};
    }

    for (std::size_t layerIndex = 0; layerIndex < layers.layers.size(); ++layerIndex) {
        const FrameLayerTileRenderResult &layer = layers.layers[layerIndex];
        if (!layer.ok()) {
            return {{}, layer.status, layer.message};
        }
        if (layer.layerIndex != layerIndex) {
            return {{}, FrameRenderStatus::InvalidDocument,
                    "layer render results must remain in bottom-to-top document order"};
        }
        if (!layer.spatial && layer.role != LayerRole::ControlNet) {
            return {{}, FrameRenderStatus::InvalidDocument, "nonspatial layers must have a conditioning role"};
        }
        if (layer.visible && layer.spatial && layer.tiles.size() != layers.requests.size()) {
            return {{}, FrameRenderStatus::InvalidRegion,
                    "each visible layer must provide one tile per requested region"};
        }
    }

    FrameTileRenderResult result;
    result.tiles.reserve(layers.requests.size());
    // A normal, unmasked bottom layer over transparent black is already the
    // correct starting surface. Only consume owned render results, and keep a
    // clipped group intact because it needs the unmodified base as a mask.
    bool adoptBase = owned && layers.artboards.empty() && layers.groups.groups().empty() && !layers.layers.empty();
    if (adoptBase) {
        const auto &base = layers.layers.front();
        adoptBase = base.visible && base.spatial && base.role == LayerRole::Artwork &&
            !base.artboardId && !base.clippedToBelow && !base.blendIf &&
            base.opacity == 1 && base.fillOpacity == 1 && base.blendMode == RasterBlendMode::SourceOver && !base.adjustment;
        if (adoptBase) for (std::size_t i = 1; i < layers.layers.size(); ++i) {
            const auto &next = layers.layers[i];
            if (next.role == LayerRole::Artwork && !next.artboardId) {
                if (next.clippedToBelow) adoptBase = false;
                break;
            }
        }
    }
    for (std::size_t requestIndex = 0;
         requestIndex < layers.requests.size();
         ++requestIndex) {
        const FrameRenderTileRequest &request = layers.requests[requestIndex];
        if (!validOutputExtent(request.outputExtent) || request.region.extent.width <= 0
            || request.region.extent.height <= 0) {
            return {{}, FrameRenderStatus::InvalidRegion,
                    "composed layer output extent must be positive and valid"};
        }

        // Validate tile geometry before composing any artboard groups.
        for (const FrameLayerTileRenderResult &layer : layers.layers) {
            if (!layer.visible || layer.role == LayerRole::ControlNet) {
                continue;
            }
            const FrameRenderTile &tile = layer.tiles[requestIndex];
            const std::uint64_t expectedPixels =
                static_cast<std::uint64_t>(request.outputExtent.width)
                * static_cast<std::uint64_t>(request.outputExtent.height);
            if (!sameRegion(tile.region, request.region)
                || tile.pixels.width != request.outputExtent.width
                || tile.pixels.height != request.outputExtent.height
                || tile.pixels.pixels.size() != expectedPixels) {
                return {{}, FrameRenderStatus::InvalidRegion,
                        "layer tile geometry must match its requested region and output extent"};
            }

        }

        std::string compositionError;
        const auto applyAdjustment = [&](RasterLayer &target,const FrameLayerTileRenderResult &layer) {
            auto adjusted=adjustRaster(target,*layer.adjustment);
            if (!adjusted.ok()) { compositionError=std::move(adjusted.error); return; }
            RasterMask coverage{request.outputExtent,{}};
            const auto &pixels=layer.tiles[requestIndex].pixels.pixels;
            coverage.alpha.reserve(pixels.size());
            for (auto pixel:pixels)
                coverage.alpha.push_back(static_cast<std::uint8_t>(std::lround((pixel>>24)*layer.opacity*layer.fillOpacity)));
            auto blended=blendRaster(target,adjusted.pixels,coverage);
            if (!blended.ok()) { compositionError=std::move(blended.error); return; }
            target=std::move(blended.pixels);
        };
        const auto appendContent = [&](const std::optional<std::string> &id, RasterLayer &destination) {
            std::vector<const FrameLayerTileRenderResult *> content;
            for (const auto &layer : layers.layers) {
                if (layer.role == LayerRole::Artwork && layer.artboardId == id) content.push_back(&layer);
            }
            if (!layers.groups.groups().empty()) {
                // Build an ordered tree from the already validated flat layer
                // order. Indices stay stable when the vector reallocates.
                struct Node {
                    const LayerGroup *group=nullptr;
                    const FrameLayerTileRenderResult *layer=nullptr;
                    std::vector<std::size_t> children;
                };
                std::vector<Node> nodes(1);
                nodes.reserve(1+content.size()+layers.groups.groups().size());
                std::unordered_map<std::string_view,std::size_t> groupNodes;
                for (const auto *layer:content) {
                    std::vector<const LayerGroup *> path;
                    auto groupId=layers.groups.groupOf(layer->layerId);
                    while (!groupId.empty()) {
                        const auto *group=layers.groups.find(groupId);
                        if (!group || path.size()>layers.groups.groups().size()) break;
                        path.push_back(group); groupId=group->parentId;
                    }
                    std::size_t parent=0;
                    for (auto group=path.rbegin();group!=path.rend();++group) {
                        auto found=groupNodes.find((*group)->id);
                        if (found==groupNodes.end()) {
                            const auto index=nodes.size(); nodes.push_back(Node{*group,nullptr,{}});
                            nodes[parent].children.push_back(index); groupNodes.emplace((*group)->id,index);
                            parent=index;
                        } else parent=found->second;
                    }
                    const auto index=nodes.size(); nodes.push_back(Node{nullptr,layer,{}});
                    nodes[parent].children.push_back(index);
                }
                std::function<void(std::size_t,RasterLayer &)> compose = [&](std::size_t index,RasterLayer &target) {
                    const auto &children=nodes[index].children;
                    for (std::size_t i=0;i<children.size();) {
                        const auto &node=nodes[children[i]];
                        if (node.group) {
                            if (node.group->visible) {
                                const auto &mask=node.group->mask;
                                const auto &vectorMask=node.group->vectorMask;
                                if (mask && mask->enabled && (!mask->coverage || !*mask->coverage ||
                                    !std::isfinite(mask->density) || mask->density<0 || mask->density>1 ||
                                    !canvas_affine_detail::invertible(mask->transform))) {
                                    compositionError="invalid group mask"; return;
                                }
                                MaskTileCache vectorCache;
                                std::optional<PreparedMask> vector;
                                if (vectorMask && vectorMask->enabled) {
                                    const auto &m=*vectorMask;
                                    const auto asset=std::ranges::find(layers.groupVectorMaskAssets,m.assetId,&VectorAsset::id);
                                    const auto unit=[](double v){return std::isfinite(v) && v>=0 && v<=1;};
                                    if (asset==layers.groupVectorMaskAssets.end() || asset->viewport.width<=0 ||
                                        asset->viewport.height<=0 || m.linkedToLayer || !unit(m.density) ||
                                        !unit(m.outsideCoverage) || !std::isfinite(m.featherRadius) ||
                                        m.featherRadius<0 || m.featherRadius>128 ||
                                        static_cast<unsigned>(m.channel)>static_cast<unsigned>(MaskChannel::Alpha) ||
                                        !canvas_affine_detail::invertible(m.transform)) {
                                        compositionError="invalid or missing group vector mask";return;
                                    }
                                    vector=prepareGroupVectorMask(m,*asset,vectorCache);
                                }
                                // A pass-through group must see the real
                                // backdrop for its blend modes and adjustments.
                                // Retain that backdrop, then blend the group's
                                // complete change by its document-space mask.
                                const auto before=(mask && mask->enabled) || vector ? std::optional<RasterLayer>(target) : std::nullopt;
                                if (node.group->mode==LayerGroupMode::PassThrough) compose(children[i],target);
                                else {
                                    auto isolated=makeRasterLayer(request.outputExtent.width,request.outputExtent.height,0);
                                    compose(children[i],isolated);
                                    if (!compositionError.empty()) return;
                                    const auto &appearance=node.group->appearance;
                                    FrameLayerTileRenderResult metadata;
                                    metadata.layerId=node.group->id;metadata.blendMode=appearance.blendMode;
                                    metadata.blendIf=appearance.blendIf;
                                    double opacity=appearance.opacity*appearance.fillOpacity;
                                    if (!appearance.styles.effects.empty()) {
                                        const double sx=double(request.outputExtent.width)/request.region.extent.width;
                                        const double sy=double(request.outputExtent.height)/request.region.extent.height;
                                        auto styled=LayerStyleEvaluator{}(isolated,appearance.styles,appearance.fillOpacity,sx,sy);
                                        if (!styled.ok()) {compositionError=std::move(styled.error);return;}
                                        isolated=std::move(styled.pixels);opacity=appearance.opacity;
                                        if (id && !layers.deferArtboardClipping) {
                                            const auto board=std::find_if(layers.artboards.begin(),layers.artboards.end(),
                                                [&](const auto &value) {return value.id==*id;});
                                            if (board!=layers.artboards.end()) clipToArtboard(isolated,*board,request);
                                        }
                                    }
                                    compositeTile(target,isolated,metadata,request,opacity);
                                }
                                if (before && compositionError.empty()) {
                                    RasterMask coverage{request.outputExtent,{}};
                                    coverage.alpha.reserve(target.pixels.size());
                                    for (int y=0;y<request.outputExtent.height;++y)
                                        for (int x=0;x<request.outputExtent.width;++x)
                                            coverage.alpha.push_back(static_cast<std::uint8_t>(std::lround(
                                                (mask && mask->enabled ? groupMaskCoverage(*mask,request,x,y) : 1.0)*
                                                maskCoverage(vector,request,x,y)*255)));
                                    auto blended=blendRaster(*before,target,coverage);
                                    if (!blended.ok()) { compositionError=std::move(blended.error); return; }
                                    target=std::move(blended.pixels);
                                }
                            }
                            ++i; continue;
                        }
                        const auto &base=*node.layer;
                        if (base.clippedToBelow) { ++i; continue; }
                        if (base.adjustment) { if (base.visible) applyAdjustment(target,base); ++i; continue; }
                        std::size_t end=i+1;
                        while (end<children.size() && nodes[children[end]].layer && nodes[children[end]].layer->clippedToBelow) ++end;
                        if (base.visible) {
                            const auto &pixels=base.tiles[requestIndex].pixels;
                            if (end==i+1) compositeTile(target,pixels,base,request,base.opacity*base.fillOpacity);
                            else if (base.blendClippedAsGroup) {
                                auto clipped=pixels;
                                for (auto &p:clipped.pixels) {
                                    const auto alpha=std::uint32_t(std::lround((p>>24)*base.fillOpacity));
                                    p=alpha ? (alpha<<24)|(p&0x00ffffffU) : 0;
                                }
                                for (auto child=i+1;child<end;++child) {
                                    const auto &part=*nodes[children[child]].layer;
                                    if (part.visible) compositeTile(clipped,part.tiles[requestIndex].pixels,part,request,part.opacity*part.fillOpacity,true);
                                }
                                compositeTile(target,clipped,base,request,base.opacity);
                            } else {
                                compositeTile(target,pixels,base,request,base.opacity*base.fillOpacity);
                                for (auto child=i+1;child<end;++child) {
                                    const auto &part=*nodes[children[child]].layer;
                                    if (part.visible) compositeTile(target,part.tiles[requestIndex].pixels,part,request,
                                        part.opacity*part.fillOpacity*base.opacity*base.fillOpacity,false,&pixels);
                                }
                            }
                        }
                        i=end;
                    }
                };
                compose(0,destination);
                return;
            }
            for (std::size_t i = 0; i < content.size();) {
                const auto &base = *content[i];
                if (adoptBase && &base == &layers.layers.front()) { ++i; continue; }
                if (base.clippedToBelow) { ++i; continue; }
                if (base.adjustment) { if (base.visible) applyAdjustment(destination,base); ++i; continue; }
                std::size_t end = i+1;
                while (end < content.size() && content[end]->clippedToBelow) ++end;
                if (base.visible) {
                    const auto &pixels = base.tiles[requestIndex].pixels;
                    if (end == i+1) compositeTile(destination,pixels,base,request,base.opacity*base.fillOpacity);
                    else if (base.blendClippedAsGroup) {
                        auto group = pixels;
                        for (auto &p : group.pixels) {
                            const auto alpha = std::uint32_t(std::lround((p >> 24)*base.fillOpacity));
                            p = alpha ? (alpha << 24) | (p & 0x00ffffffU) : 0;
                        }
                        for (std::size_t child = i+1; child < end; ++child) {
                            const auto &layer = *content[child];
                            if (layer.visible) compositeTile(group,layer.tiles[requestIndex].pixels,layer,request,
                                layer.opacity*layer.fillOpacity,true);
                        }
                        compositeTile(destination,group,base,request,base.opacity);
                    } else {
                        compositeTile(destination,pixels,base,request,base.opacity*base.fillOpacity);
                        for (std::size_t child = i+1; child < end; ++child) {
                            const auto &layer = *content[child];
                            if (layer.visible) compositeTile(destination,layer.tiles[requestIndex].pixels,layer,request,
                                layer.opacity*layer.fillOpacity*base.opacity*base.fillOpacity,false,&pixels);
                        }
                    }
                }
                i = end;
            }
        };
        RasterLayer composed;
        if (adoptBase) {
            composed = std::move(owned->layers.front().tiles[requestIndex].pixels);
            // Source-over-transparent canonicalizes fully transparent pixels.
            for (auto &pixel : composed.pixels) if (!(pixel >> 24)) pixel = 0;
        } else {
            composed = makeRasterLayer(request.outputExtent.width,request.outputExtent.height,0);
        }
        for (const auto &a : layers.artboards) {
            if (!a.visible) continue;
            auto group = makeRasterLayer(request.outputExtent.width,request.outputExtent.height,a.backgroundArgb);
            if (!layers.deferArtboardClipping) clipToArtboard(group,a,request);
            appendContent(a.id,group);
            if (layers.deferArtboardClipping) clipToArtboard(group,a,request);
            FrameLayerTileRenderResult metadata;
            compositeTile(composed,group,metadata,request,1);
        }
        appendContent(std::nullopt,composed);
        if (!compositionError.empty()) return {{},FrameRenderStatus::AssetResolutionFailed,std::move(compositionError)};

        if (layers.outputRequests.empty()) result.tiles.push_back({request.region,std::move(composed)});
        else {
            const auto &out=layers.outputRequests[requestIndex];
            const auto dx=std::int64_t(out.region.origin.x)-request.region.origin.x;
            const auto dy=std::int64_t(out.region.origin.y)-request.region.origin.y;
            if (dx<0 || dy<0 || out.region.extent.width<=0 || out.region.extent.height<=0 ||
                dx+out.region.extent.width>request.region.extent.width ||
                dy+out.region.extent.height>request.region.extent.height ||
                !validOutputExtent(out.outputExtent) ||
                std::int64_t(out.region.extent.width)*request.outputExtent.width!=
                    std::int64_t(out.outputExtent.width)*request.region.extent.width ||
                std::int64_t(out.region.extent.height)*request.outputExtent.height!=
                    std::int64_t(out.outputExtent.height)*request.region.extent.height ||
                (dx*request.outputExtent.width)%request.region.extent.width ||
                (dy*request.outputExtent.height)%request.region.extent.height)
                return {{},FrameRenderStatus::InvalidRegion,"invalid group effect crop geometry"};
            const auto x=dx*request.outputExtent.width/request.region.extent.width;
            const auto y=dy*request.outputExtent.height/request.region.extent.height;
            if (x+out.outputExtent.width>request.outputExtent.width || y+out.outputExtent.height>request.outputExtent.height)
                return {{},FrameRenderStatus::InvalidRegion,"group effect crop exceeds its padded tile"};
            auto cropped=makeRasterLayer(out.outputExtent.width,out.outputExtent.height);
            for (int row=0;row<out.outputExtent.height;++row)
                std::copy_n(composed.pixels.begin()+std::size_t(y+row)*request.outputExtent.width+std::size_t(x),
                            out.outputExtent.width,cropped.pixels.begin()+std::size_t(row)*out.outputExtent.width);
            result.tiles.push_back({out.region,std::move(cropped)});
        }
    }
    return result;
}

FrameTileRenderResult composeFrameLayers(const FrameLayerBatchRenderResult &layers)
{
    return composeFrameLayersImpl(layers, nullptr);
}

FrameTileRenderResult renderFrameTiles(
    const Document &document,
    FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests)
{
    return renderFrameTiles(document, frame, requests, {});
}

FrameTileRenderResult renderFrameTiles(
    const Document &document, FrameIndex frame,
    const std::vector<FrameRenderTileRequest> &requests,
    std::span<const FrameBitmapOverlay> overlays)
{
    auto layers = renderFrameLayers(document, frame, requests, overlays);
    return composeFrameLayersImpl(layers, &layers);
}

} // namespace iiSharedCanvas
