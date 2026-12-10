#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace iiSharedCanvas {

// A non-printing note belongs to a document, independently of layer order,
// visibility or flattening. Coordinates are finite document-space pixels;
// the owner stores the UTF-8 text and author and serializes concurrent edits.
// The optional opaque ARGB icon color is presentation metadata, not artwork.
struct DocumentNote final {
    std::string id;
    std::string text;
    std::string author;
    double x = 0;
    double y = 0;
    std::optional<std::uint32_t> iconArgb;

    bool operator==(const DocumentNote &) const = default;
};

} // namespace iiSharedCanvas
