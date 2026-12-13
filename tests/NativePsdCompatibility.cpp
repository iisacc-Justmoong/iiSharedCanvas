#include <iiSharedCanvasNative.h>
#include <iiFileProviderNative.h>

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <string_view>

using namespace iiSharedCanvas;

namespace {
// The test owns every input and compares the exported document with the
// independent native renderer. No user file or external service is accessed.
void require(bool condition, const char *message)
{
    if (!condition) throw std::runtime_error(message);
}

bool warns(const MediaIoResult &result, std::string_view text)
{
    return std::any_of(result.warnings.begin(), result.warnings.end(),
        [text](const std::string &value) { return value.find(text) != std::string::npos; });
}

// Inspect the independently specified PSD record, so a matching encoder and
// decoder cannot hide a wrong mask coordinate or link flag in a round trip.
std::uint32_t be32(const std::vector<std::uint8_t> &bytes, std::size_t offset)
{
    require(offset <= bytes.size() && bytes.size() - offset >= 4, "PSD fixture is truncated");
    return (std::uint32_t(bytes[offset]) << 24) | (std::uint32_t(bytes[offset + 1]) << 16) |
           (std::uint32_t(bytes[offset + 2]) << 8) | bytes[offset + 3];
}

void checkMaskRecord(const std::vector<std::uint8_t> &bytes, std::uint32_t left, std::uint8_t flag)
{
    std::size_t offset = 26;
    offset += 4 + be32(bytes, offset); // Color-mode data.
    offset += 4 + be32(bytes, offset); // Image resources.
    offset += 4 + 4 + 2;              // Layer section, info and count.
    offset += 16;                     // Layer bounds.
    require(offset + 2 <= bytes.size() && bytes[offset] == 0 && bytes[offset + 1] == 5,
            "PSD fixture does not contain five channels");
    offset += 2 + 5 * 6 + 12 + 4;    // Channels, blend and extra-data length.
    require(be32(bytes, offset) == 20 && be32(bytes, offset + 8) == left,
            "PSD mask bounds must be in absolute document coordinates");
    require(offset + 22 <= bytes.size() && bytes[offset + 21] == flag,
            "PSD mask linking flag is incorrect");
}

Document maskedDrawing()
{
    Document document;
    document.extent = {4, 3};
    auto paint = makeRasterLayer(3, 2, 0xffc03060U);
    paint.pixels[2] = 0x804080c0U;
    document.assets.emplace_back(RasterAsset{"paint", std::move(paint)});
    auto coverage = makeRasterLayer(2, 2, 0xff000000U);
    coverage.pixels = {0xff000000U, 0xff808080U, 0xffffffffU, 0xff404040U};
    document.assets.emplace_back(RasterAsset{"mask", std::move(coverage)});
    StaticBitmapLayer layer{{"paint-layer", "Paint"}, StaticSource{"paint"}};
    layer.properties.transform.translationX = 1;
    LayerMask mask;
    mask.assetId = "mask";
    mask.outsideCoverage = 0;
    mask.transform.translationX = 1;
    layer.properties.appearance.rasterMask = mask;
    document.layers.emplace_back(std::move(layer));
    return document;
}

Document vectorDrawing()
{
    Document document;
    document.extent = {4, 3};
    document.assets.emplace_back(RasterAsset{"paint", makeRasterLayer(4, 3, 0xff224466U)});
    document.layers.emplace_back(StaticBitmapLayer{{"paint-layer", "Paint"}, StaticSource{"paint"}});
    VectorPath path;
    path.commands = {MoveTo{{0, 0}}, LineTo{{3, 0}}, LineTo{{3, 2}}, LineTo{{0, 2}}, ClosePath{}};
    path.fill = SolidPaint{0xffff8040U};
    document.assets.emplace_back(VectorAsset{"vector", {4, 3}, {path}});
    document.layers.emplace_back(StaticVectorLayer{{"vector-layer", "Vector"}, StaticSource{"vector"}});
    return document;
}
} // namespace

int main(int argc, char **argv)
{
    try {
        const auto source = maskedDrawing();
        const auto before = encodeIisc(source);
        require(before.ok(), "Cannot serialize the source drawing");
        const auto encoded = encodePsd(source);
        require(encoded.ok(), "A simple editable raster mask should export as a PSD user mask");
        if (argc == 2) {
            // The caller explicitly supplies a new verification fixture path.
            // The file provider performs exclusive creation; no path is kept.
            iiFileProvider::native::File::create(argv[1],
                {reinterpret_cast<const char *>(encoded.bytes.data()), encoded.bytes.size()});
        }
        checkMaskRecord(encoded.bytes, 2, 0);
        require(encodeIisc(source).bytes == before.bytes, "PSD export modified its source drawing");
        const auto imported = decodeLayeredDocument(encoded.bytes);
        require(imported.ok(), "A PSD with an ordinary raster mask should reopen");
        require(imported.document.layers.size() == 1, "The PSD mask changed the layer count");
        const auto &mask = layerProperties(imported.document.layers[0]).appearance.rasterMask;
        require(mask.has_value() && mask->linkedToLayer && mask->outsideCoverage == 0,
                "The editable mask and its coordinate relationship must be retained");
        const auto *maskAsset = findAsset(imported.document, mask->assetId);
        require(maskAsset && std::holds_alternative<RasterAsset>(*maskAsset), "PSD mask pixels were not retained");
        require(std::get<RasterAsset>(*maskAsset).pixels.pixels == std::get<RasterAsset>(source.assets[1]).pixels.pixels,
                "PSD mask coverage changed");
        require(renderFrame(source, 0).pixels.pixels == renderFrame(imported.document, 0).pixels.pixels,
                "Editable PSD mask changed the rendered drawing");
        auto unlinked = source;
        auto &unlinkedMask = *layerProperties(unlinked.layers[0]).appearance.rasterMask;
        unlinkedMask.linkedToLayer = false;
        unlinkedMask.transform.translationX = 2;
        const auto unlinkedPsd = encodePsd(unlinked);
        require(unlinkedPsd.ok(), "An unlinked editable mask should export");
        checkMaskRecord(unlinkedPsd.bytes, 2, 1);
        const auto unlinkedImported = decodeLayeredDocument(unlinkedPsd.bytes);
        require(unlinkedImported.ok() && !layerProperties(unlinkedImported.document.layers[0]).appearance.rasterMask->linkedToLayer &&
                renderFrame(unlinked, 0).pixels.pixels == renderFrame(unlinkedImported.document, 0).pixels.pixels,
                "The unlinked mask and its appearance must survive PSD import");
        const auto frame = renderFrame(source, 0);
        const auto count = frame.pixels.pixels.size();
        require(encoded.bytes.size() >= 2 + count * 4, "PSD merged image is missing");
        const auto merged = encoded.bytes.size() - 2 - count * 4;
        require(encoded.bytes[merged] == 0 && encoded.bytes[merged + 1] == 0, "PSD merged image is not raw");
        for (std::size_t pixel = 0; pixel < count; ++pixel) {
            for (std::size_t channel = 0; channel < 4; ++channel) {
                const unsigned shift = channel == 3 ? 24 : unsigned(16 - 8 * channel);
                const auto alpha = (frame.pixels.pixels[pixel] >> 24) & 255U;
                const auto straight = (frame.pixels.pixels[pixel] >> shift) & 255U;
                const auto expected = channel == 3 ? alpha : (straight * alpha + 255U * (255U - alpha) + 127U) / 255U;
                require(encoded.bytes[merged + 2 + channel * count + pixel] ==
                            std::uint8_t(expected),
                        "PSD merged preview must include the mask and white matte");
            }
        }

        auto unsupported = source;
        layerProperties(unsupported.layers[0]).appearance.rasterMask->featherRadius = 2;
        require(!encodePsd(unsupported).ok(), "Unrepresented mask feather must not be discarded");
        unsupported = source;
        std::get<RasterAsset>(unsupported.assets[1]).pixels.pixels[0] = 0xff102030U;
        require(!encodePsd(unsupported).ok(), "Colored mask channels must not be silently converted");
        auto truncated = encoded.bytes;
        truncated.resize(truncated.size() / 2);
        require(!decodeLayeredDocument(truncated).ok(), "Truncated PSD mask data was accepted");

        const auto vector = vectorDrawing();
        const auto vectorPsd = encodePsd(vector);
        require(vectorPsd.ok(), "Drawing with a vector layer should export as a PSD Smart Object");
        require(decodeLayeredDocument(vectorPsd.bytes).result.code == MediaIoCode::UnsupportedFeature,
                "Strict import must continue to reject unconverted Smart Objects");
        const auto compatible = decodePsdSmartObjectCaches(vectorPsd.bytes);
        require(compatible.ok() && warns(compatible.result, "raster"),
                "Explicit Smart Object cache import must disclose the loss of editable source");
        require(compatible.document.layers.size() == 2 &&
                std::holds_alternative<StaticBitmapLayer>(compatible.document.layers[1]),
                "Smart Object cache should become a separate raster layer");
        require(renderFrame(vector, 0).pixels.pixels == renderFrame(compatible.document, 0).pixels.pixels,
                "Smart Object cache import changed the rendered frame");
        auto broken = vectorPsd.bytes;
        broken.resize(broken.size() / 2);
        require(!decodePsdSmartObjectCaches(broken).ok(), "Truncated Smart Object PSD was accepted");
        broken = vectorPsd.bytes;
        constexpr std::string_view smartKey = "SoLd";
        const auto key = std::search(broken.begin(), broken.end(), smartKey.begin(), smartKey.end());
        require(key != broken.end(), "Smart Object record is missing from the fixture");
        *key = 'X';
        require(!decodePsdSmartObjectCaches(broken).ok(), "Unknown PSD layer features were ignored");
        std::cout << "NATIVE_PSD_COMPATIBILITY_OK\n";
        return 0;
    } catch (const std::exception &error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
