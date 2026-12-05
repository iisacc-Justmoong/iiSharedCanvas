#pragma once

#include "../Document/Document.h"

#include <cstdint>
#include <optional>

namespace iiSharedCanvas::layered_detail {

// PSD stores a floating-point physical pixel width / height, while Document
// stores a positive rational. These results distinguish malformed input from a
// valid value that cannot meet the Document representation's error bound.
enum class PsdAspectError { None, Invalid, Unsupported };
struct PsdAspectResult {
    std::optional<DocumentPixelAspectRatio> ratio;
    PsdAspectError error = PsdAspectError::None;
};

// Convert the eight big-endian PSD bytes after Reader has assembled their bits.
// This pure operation owns no data and touches no external resources. It uses
// bounded continued fractions so hostile input cannot cause overflow or an
// unbounded loop. The first nearly exact convergent preserves simple ratios;
// otherwise the best bounded approximation must satisfy the documented error.
PsdAspectResult psdPixelAspect(std::uint32_t high, std::uint32_t low) noexcept;

} // namespace iiSharedCanvas::layered_detail
