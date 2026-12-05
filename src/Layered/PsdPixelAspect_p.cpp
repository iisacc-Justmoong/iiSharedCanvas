#include "PsdPixelAspect_p.hpp"

#include <algorithm>
#include <bit>
#include <cmath>
#include <limits>

namespace iiSharedCanvas::layered_detail {

PsdAspectResult psdPixelAspect(std::uint32_t high, std::uint32_t low) noexcept
{
    const double value = std::bit_cast<double>((std::uint64_t(high) << 32) | low);
    if (!std::isfinite(value) || value <= 0) { return {{}, PsdAspectError::Invalid}; }
    constexpr std::uint64_t limit = std::numeric_limits<std::uint32_t>::max();
    const long double target = value;
    // Compare in the stored double's domain: the exact 1/limit rounds slightly
    // down when encoded, especially when long double has extra precision.
    const double leastStoredValue = static_cast<double>(1.0L / limit);
    if (value > static_cast<double>(limit) || value < leastStoredValue) {
        return {{}, PsdAspectError::Unsupported};
    }

    std::uint64_t p0 = 0, p1 = 1, q0 = 1, q1 = 0;
    long double remainder = target;
    long double bestError = std::numeric_limits<long double>::infinity();
    std::optional<DocumentPixelAspectRatio> best;
    for (int iteration = 0; iteration < 64; ++iteration) {
        const auto maximumStep = std::min(p1 ? (limit - p0) / p1 : limit,
                                          q1 ? (limit - q0) / q1 : limit);
        const long double whole = std::floor(remainder);
        const bool bounded = !std::isfinite(whole) || whole > maximumStep;
        const auto step = bounded ? maximumStep : static_cast<std::uint64_t>(whole);
        const auto p = step * p1 + p0;
        const auto q = step * q1 + q0;
        if (p && q) {
            const auto error = std::abs(static_cast<long double>(p) / q - target) / target;
            if (error < bestError) {
                bestError = error;
                best = DocumentPixelAspectRatio{static_cast<std::uint32_t>(p),
                                                static_cast<std::uint32_t>(q)};
            }
            if (error <= 4 * std::numeric_limits<double>::epsilon()) { return {best, PsdAspectError::None}; }
        }
        if (bounded || remainder == whole) { break; }
        p0 = p1; p1 = p; q0 = q1; q1 = q;
        remainder = 1.0L / (remainder - whole);
    }
    if (best && bestError <= 1.0e-12L) { return {best, PsdAspectError::None}; }
    return {{}, PsdAspectError::Unsupported};
}

} // namespace iiSharedCanvas::layered_detail
