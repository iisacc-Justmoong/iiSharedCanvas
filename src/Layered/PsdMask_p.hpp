#pragma once

#include "Document/Document.h"

#include <cmath>
#include <cstdint>
#include <expected>
#include <limits>
#include <string>

namespace iiSharedCanvas::layered_detail {

// A borrowed, directly representable PSD user mask. Its owner and referenced
// pixels must outlive encoding; this value neither mutates nor owns them.
struct PsdMaskExport {
    const RasterAsset *asset = nullptr;
    std::int32_t left = 0, top = 0;
    std::uint8_t outside = 0;
    bool linked = false;
};

// Map only the lossless 8-bit grayscale subset. A rejected mask remains in
// the caller's document and must not be replaced by a flattened projection.
// All coordinates and sizes are checked before narrowing to PSD's int32.
inline std::expected<PsdMaskExport, std::string> psdMaskExport(
    const Document &document, const LayerProperties &properties, CanvasOrigin origin)
{
    const auto &mask = *properties.appearance.rasterMask;
    const auto *asset = findAsset(document, mask.assetId);
    const auto *raster = asset ? std::get_if<RasterAsset>(asset) : nullptr;
    if (!raster || raster->nativeMask || raster->nativeColor || raster->textSource || raster->scene3D)
        return std::unexpected("PSD cannot preserve this raster mask's native source");
    if (!mask.enabled || mask.inverted || mask.density != 1 || mask.featherRadius != 0 ||
        mask.channel != MaskChannel::Luminance || (mask.outsideCoverage != 0 && mask.outsideCoverage != 1))
        return std::unexpected("PSD cannot preserve these raster mask parameters");
    const auto &m = mask.transform;
    const auto &l = properties.transform;
    if (m.m11 != 1 || m.m12 != 0 || m.m21 != 0 || m.m22 != 1 ||
        std::floor(m.translationX) != m.translationX || std::floor(m.translationY) != m.translationY ||
        (mask.linkedToLayer && (l.m11 != 1 || l.m12 != 0 || l.m21 != 0 || l.m22 != 1 ||
            std::floor(l.translationX) != l.translationX || std::floor(l.translationY) != l.translationY)))
        return std::unexpected("PSD cannot preserve this raster mask transform");
    // PSD stores mask bounds in document coordinates regardless of its link
    // flag. Native linked masks instead store a transform local to the layer.
    const double left = m.translationX + (mask.linkedToLayer ? l.translationX : 0) - origin.x;
    const double top = m.translationY + (mask.linkedToLayer ? l.translationY : 0) - origin.y;
    const auto min = double(std::numeric_limits<std::int32_t>::min());
    const auto max = double(std::numeric_limits<std::int32_t>::max());
    if (left < min || top < min || left + raster->pixels.width > max || top + raster->pixels.height > max)
        return std::unexpected("PSD raster mask coordinates exceed their integer range");
    for (const auto pixel : raster->pixels.pixels) {
        const auto red = (pixel >> 16) & 255U, green = (pixel >> 8) & 255U, blue = pixel & 255U;
        if ((pixel >> 24) != 255U || red != green || green != blue)
            return std::unexpected("PSD requires opaque grayscale raster mask pixels");
    }
    return PsdMaskExport{raster, std::int32_t(left), std::int32_t(top),
                         std::uint8_t(mask.outsideCoverage == 1 ? 255 : 0), mask.linkedToLayer};
}

} // namespace iiSharedCanvas::layered_detail
