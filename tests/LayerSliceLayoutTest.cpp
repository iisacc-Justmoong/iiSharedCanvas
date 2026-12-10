#include <Document/LayerSliceLayout.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <limits>
#include <string_view>
#include <vector>

using namespace iiSharedCanvas;

namespace {
int failures = 0;

// Each assertion is independent, so later geometry checks still run.
void expect(bool value, std::string_view message)
{
    if (!value) { ++failures; std::cerr << message << '\n'; }
}

bool contains(const CanvasRegion &r, int x, int y)
{
    return x >= r.origin.x && y >= r.origin.y &&
           std::int64_t(x) < std::int64_t(r.origin.x) + r.extent.width &&
           std::int64_t(y) < std::int64_t(r.origin.y) + r.extent.height;
}

// Validate coverage by pixels on a small reference canvas, including overlap.
void coverageAndDeterminism()
{
    const CanvasRegion canvas{{0, 0}, {6, 5}};
    const std::array occupied{CanvasRegion{{1, 1}, {3, 3}}, CanvasRegion{{3, 0}, {3, 3}}};
    auto result = LayerSliceLayout{}.execute({canvas, occupied, 10000});
    expect(result.has_value(), "overlapping slices produce a layout");
    if (!result) return;
    for (int y=0; y<5; ++y) for (int x=0; x<6; ++x) {
        const auto count=std::ranges::count_if(*result,[&](const auto &r) { return contains(r,x,y); });
        const bool covered=std::ranges::any_of(occupied,[&](const auto &r) { return contains(r,x,y); });
        expect(count==(covered ? 0 : 1), "automatic slices cover every remaining pixel exactly once");
    }
    const std::array reversed{occupied[1],occupied[0]};
    const auto reordered=LayerSliceLayout{}.execute({canvas,reversed,10000});
    expect(reordered && *reordered==*result, "input order does not change the automatic layout");
}

// Geometry stays in the explicit canvas and malformed requests return no data.
void limitsAndClipping()
{
    const CanvasRegion canvas{{-2, -1}, {5, 4}};
    const std::array<CanvasRegion,0> empty{};
    const auto whole=LayerSliceLayout{}.execute({canvas,empty,100});
    expect(whole && *whole==std::vector<CanvasRegion>{canvas}, "no explicit slices yields one canvas slice");
    const std::array outside{CanvasRegion{{-4,-3},{4,4}},CanvasRegion{{10,10},{2,2}}};
    const auto clipped=LayerSliceLayout{}.execute({canvas,outside,1000});
    expect(clipped.has_value(), "partially or wholly outside slices can be clipped");
    if (clipped) for (const auto &r:*clipped)
        expect(r.extent.width>0 && r.extent.height>0 && r.origin.x>=-2 && r.origin.y>=-1 &&
               std::int64_t(r.origin.x)+r.extent.width<=3 && std::int64_t(r.origin.y)+r.extent.height<=3,
               "automatic slices remain within the finite canvas");
    const std::array full{canvas};
    const auto covered=LayerSliceLayout{}.execute({canvas,full,100});
    expect(covered && covered->empty(), "a fully occupied canvas has no automatic slices");
    const std::array invalid{CanvasRegion{{0,0},{0,2}}};
    expect(!LayerSliceLayout{}.execute({canvas,invalid,100}), "empty explicit rectangles are rejected");
    expect(!LayerSliceLayout{}.execute({{{0,0},{0,2}},empty,100}), "an empty canvas is rejected");
    expect(!LayerSliceLayout{}.execute({canvas,outside,1}), "exhausting the work budget returns an error");
    const auto limit=std::numeric_limits<std::int32_t>::max();
    const CanvasRegion finalPixel{{limit,limit},{1,1}};
    const auto edge=LayerSliceLayout{}.execute({finalPixel,empty,100});
    expect(edge && *edge==std::vector<CanvasRegion>{finalPixel}, "the final representable pixel stays valid");
    expect(!LayerSliceLayout{}.execute({{{limit,0},{2,1}},empty,100}),
           "canvas coordinates beyond the representable domain are rejected");
}
}

int main()
{
    coverageAndDeterminism();
    limitsAndClipping();
    return failures ? 1 : 0;
}
