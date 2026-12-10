#pragma once

#include "Document/Document.h"

#include <cstddef>
#include <cstdint>
#include <variant>
#include <vector>

namespace iiSharedCanvas::detail {

// Lossless, bounded history payload for the asset kinds used by static artwork
// layers. The input asset remains owned by its caller while this is prepared.
class AssetHistorySnapshot final {
    struct Pixels {
        int width=0,height=0;
        bool runs=false;
        // Raw ARGB32 pixels or alternating run length and ARGB32 value.
        std::vector<std::uint32_t> words;
    };
    // The immutable scene archive is retained with its preview. Its full size
    // is charged to history even when the document shares the same buffer.
    struct Bitmap {
        std::string id;
        Pixels pixels;
        std::shared_ptr<const std::vector<std::uint8_t>> scene3D;
        std::shared_ptr<const NativeRasterColor> nativeColor;
        std::shared_ptr<const NativeMaskCoverage> nativeMask;
        std::shared_ptr<const TextRasterSource> textSource;
    };
    struct Chunk { std::int32_t column=0,row=0; Pixels pixels; };
    struct Chunked { std::string id; std::vector<Chunk> chunks; };
    struct Video { std::string id; FrameRate frameRate; std::vector<Pixels> frames; };
    // Dense samples are retained in their native, detached type. Undo is not
    // limited by the smaller default budgets for interchange file decoding.
    struct Dense { Asset asset; };
    using Value=std::variant<std::monostate,Bitmap,Chunked,Video,VectorAsset,LinkedCanvasAsset,FillLayerContent,AdjustmentLayerContent,Dense>;
    Value value_;
    std::size_t bytes_=0;

public:
    enum class Code { None, Invalid, Unsupported, BudgetExceeded };
    // Budget counts this value, populated arrays, owned strings and geometry;
    // it excludes allocator overhead and unused capacity.
    static Code capture(const Asset &asset,std::size_t budget,AssetHistorySnapshot &output);
    [[nodiscard]] bool matches(const Asset &asset) const noexcept;
    // May allocate the restored asset; the snapshot is unchanged on failure.
    [[nodiscard]] Asset restore() const;
    [[nodiscard]] std::size_t bytes() const noexcept { return bytes_; }
    [[nodiscard]] std::string_view id() const noexcept;
};
} // namespace iiSharedCanvas::detail
