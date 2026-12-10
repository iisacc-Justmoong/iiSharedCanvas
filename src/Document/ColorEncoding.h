#pragma once

// Feature discovery for applications that also support older SDK installs.
#define IISHAREDCANVAS_NATIVE_COLOR_API 1
#define IISHAREDCANVAS_NATIVE_MASK_API 1

#include <bit>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>
#include <string>
#include <vector>

namespace iiSharedCanvas {
// The working and preview profiles are owned byte values, never implicit
// system profile references. Profile parsing and transforms belong to the
// caller's color-management service; the document persists their identities.
enum class DocumentColorModel : std::uint8_t { Gray, Rgb, Cmyk, Lab, Multichannel };
enum class DocumentSampleDepth : std::uint8_t { U8=8, U16=16, F32=32 };
enum class DocumentRenderingIntent : std::uint8_t { Perceptual, Relative, Saturation, Absolute };
struct DocumentColorProfile final {
    std::string id;
    std::vector<std::uint8_t> bytes;
    bool operator==(const DocumentColorProfile&) const = default;
};
// A multichannel image may contain spot inks and independent alpha channels.
// Spot inks own their D50 Lab solid and piecewise-linear tint curve. Names and
// measurements are values; their order defines native raster channel order.
struct DocumentInkCurvePoint final {
    double input=0,output=0;
    bool operator==(const DocumentInkCurvePoint&) const = default;
};
enum class DocumentChannelKind : std::uint8_t { Spot, Alpha };
struct DocumentColorChannel final {
    DocumentChannelKind kind=DocumentChannelKind::Spot;
    std::string name;
    std::array<double,3> lab{};
    std::vector<DocumentInkCurvePoint> curve;
    bool operator==(const DocumentColorChannel&) const = default;
};
struct DocumentColorEncoding final {
    DocumentColorModel model=DocumentColorModel::Rgb;
    DocumentSampleDepth depth=DocumentSampleDepth::U8;
    DocumentRenderingIntent intent=DocumentRenderingIntent::Relative;
    bool blackPointCompensation=false;
    DocumentColorProfile working,preview;
    // Empty for process models; Multichannel has 1..56 ordered channels.
    std::vector<DocumentColorChannel> channels;
    bool operator==(const DocumentColorEncoding&) const = default;
};
// Number of interleaved color channels; zero denotes an invalid model or
// incomplete multichannel metadata. Alpha, when present, follows these.
[[nodiscard]] inline unsigned documentColorChannels(const DocumentColorEncoding& value) noexcept
{
    switch (value.model) {
    case DocumentColorModel::Gray:return 1;
    case DocumentColorModel::Rgb:case DocumentColorModel::Lab:return 3;
    case DocumentColorModel::Cmyk:return 4;
    case DocumentColorModel::Multichannel:
        return value.channels.empty() || value.channels.size()>56 ? 0U : static_cast<unsigned>(value.channels.size());
    }
    return 0;
}
// Native channels are interleaved in document color order, with optional
// final alpha. U16 and IEEE float32 use little-endian bytes. The exact preview
// snapshot prevents an ordinary 8-bit editor from silently corrupting native
// values: changed previews must be synchronized before document publication.
// The owning RasterAsset holds this value immutably and callers serialize edits.
struct NativeRasterColor final {
    bool alpha=false;
    std::vector<std::uint8_t> samples;
    std::vector<std::uint32_t> preview;
    bool operator==(const NativeRasterColor&) const = default;
};
// Independent straight mask coverage. Samples are U8, little-endian U16 or
// little-endian IEEE F32, all in [0,1]. The grayscale preview may also carry
// an independently editable 8-bit alpha channel; unchanged samples retain their
// complete precision. The RasterAsset owns this data immutably.
struct NativeMaskCoverage final {
    DocumentSampleDepth depth=DocumentSampleDepth::U8;
    std::vector<std::uint8_t> samples;
    std::vector<std::uint32_t> preview;
    bool operator==(const NativeMaskCoverage&) const = default;
};

// Read one sample without owning or mutating the input. A malformed extent,
// unsupported representation or invalid float yields no value.
[[nodiscard]] inline std::optional<double> nativeMaskCoverageAt(const NativeMaskCoverage &mask,std::size_t index) noexcept
{
    static_assert(sizeof(float)==4 && std::numeric_limits<float>::is_iec559);
    const auto width=mask.depth==DocumentSampleDepth::U8 ? 1U :
        mask.depth==DocumentSampleDepth::U16 ? 2U : mask.depth==DocumentSampleDepth::F32 ? 4U : 0U;
    if (!width || index>=mask.samples.size()/width || mask.samples.size()%width) return std::nullopt;
    std::uint32_t bits=0;for (unsigned i=0;i<width;++i) bits|=std::uint32_t(mask.samples[index*width+i])<<(i*8);
    const auto value=width==1 ? double(bits)/255. : width==2 ? double(bits)/65535. : double(std::bit_cast<float>(bits));
    return std::isfinite(value) && value>=0 && value<=1 ? std::optional<double>{value} : std::nullopt;
}
} // namespace iiSharedCanvas
