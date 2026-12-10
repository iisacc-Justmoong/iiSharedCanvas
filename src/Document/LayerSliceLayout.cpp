#include "Document/LayerSliceLayout.h"

#include <algorithm>
#include <cstdint>
#include <limits>
#include <map>
#include <new>
#include <stdexcept>
#include <utility>

namespace iiSharedCanvas {
namespace {
struct Rectangle {
    std::int64_t left, top, right, bottom;
};
struct WorkExhausted {};

// Convert without signed overflow. A canvas may end one past the largest
// representable coordinate, but every returned origin must fit in int32.
std::expected<Rectangle, std::string_view> rectangle(const CanvasRegion &region, bool canvas)
{
    if (region.extent.width <= 0 || region.extent.height <= 0)
        return std::unexpected("slice regions must have positive extents");
    const auto right = std::int64_t(region.origin.x) + region.extent.width;
    const auto bottom = std::int64_t(region.origin.y) + region.extent.height;
    constexpr auto endLimit = std::int64_t(std::numeric_limits<std::int32_t>::max()) + 1;
    if (canvas && (right > endLimit || bottom > endLimit))
        return std::unexpected("canvas coordinates cannot be represented");
    return Rectangle{region.origin.x, region.origin.y, right, bottom};
}
}

std::expected<std::vector<CanvasRegion>, std::string_view>
LayerSliceLayout::execute(const LayerSliceLayoutRequest &request) const
{
    try {
        const auto bounds = rectangle(request.canvas, true);
        if (!bounds) return std::unexpected(bounds.error());
        auto remaining = request.maximumWorkItems;
        const auto charge = [&](std::size_t amount = 1) {
            if (amount > remaining) throw WorkExhausted{};
            remaining -= amount;
        };
        if (request.occupied.size() > (std::numeric_limits<std::size_t>::max() - 2) / 2)
            return std::unexpected("slice count exceeds the addressable range");
        // Bound capacity before reserving: callers cannot obtain unbounded
        // allocation by supplying a low work allowance with a huge span.
        if (request.occupied.size() > remaining / 4)
            return std::unexpected("slice layout work budget exceeded");
        const auto capacity = request.occupied.size() * 2 + 2;
        charge(4);
        std::vector<Rectangle> occupied;
        std::vector<std::int64_t> xs{bounds->left,bounds->right}, ys{bounds->top,bounds->bottom};
        occupied.reserve(request.occupied.size()); xs.reserve(capacity); ys.reserve(capacity);
        for (const auto &input : request.occupied) {
            charge(4);
            auto candidate = rectangle(input, false);
            if (!candidate) return std::unexpected(candidate.error());
            candidate->left = std::max(candidate->left,bounds->left);
            candidate->right = std::min(candidate->right,bounds->right);
            candidate->top = std::max(candidate->top,bounds->top);
            candidate->bottom = std::min(candidate->bottom,bounds->bottom);
            if (candidate->left >= candidate->right || candidate->top >= candidate->bottom) continue;
            occupied.push_back(*candidate);
            xs.push_back(candidate->left); xs.push_back(candidate->right);
            ys.push_back(candidate->top); ys.push_back(candidate->bottom);
        }
        const auto less = [&](auto a, auto b) { charge(); return a < b; };
        std::sort(xs.begin(),xs.end(),less); std::sort(ys.begin(),ys.end(),less);
        xs.erase(std::unique(xs.begin(),xs.end()),xs.end());
        ys.erase(std::unique(ys.begin(),ys.end()),ys.end());

        std::vector<CanvasRegion> result;
        std::vector<bool> free(xs.size()-1);
        using Interval = std::pair<std::int64_t,std::int64_t>;
        std::map<Interval,std::size_t> active;
        for (std::size_t y=0; y+1<ys.size(); ++y) {
            for (std::size_t x=0; x+1<xs.size(); ++x) {
                charge();
                free[x]=true;
                for (const auto &r:occupied) {
                    charge();
                    if (xs[x]>=r.left && xs[x]<r.right && ys[y]>=r.top && ys[y]<r.bottom) {
                        free[x]=false; break;
                    }
                }
            }
            std::map<Interval,std::size_t> next;
            for (std::size_t x=0; x<free.size();) {
                if (!free[x]) { ++x; continue; }
                const auto start=x;
                while (x<free.size() && free[x]) ++x;
                charge();
                const Interval interval{xs[start],xs[x]};
                const auto prior=active.find(interval);
                if (prior!=active.end()) {
                    auto &region=result[prior->second];
                    region.extent.height=static_cast<std::int32_t>(ys[y+1]-region.origin.y);
                    next.emplace(interval,prior->second);
                } else {
                    result.push_back({{static_cast<std::int32_t>(interval.first),static_cast<std::int32_t>(ys[y])},
                        {static_cast<std::int32_t>(interval.second-interval.first),static_cast<std::int32_t>(ys[y+1]-ys[y])}});
                    next.emplace(interval,result.size()-1);
                }
            }
            active=std::move(next);
        }
        return result;
    } catch (const WorkExhausted &) {
        return std::unexpected("slice layout work budget exceeded");
    } catch (const std::bad_alloc &) {
        return std::unexpected("insufficient memory for slice layout");
    } catch (const std::length_error &) {
        return std::unexpected("slice layout exceeds the container limit");
    }
}
} // namespace iiSharedCanvas
