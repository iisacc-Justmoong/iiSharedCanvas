#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace iiSharedCanvas {
// A count marker owns an identity and finite document-space coordinates.
// It is a non-printing annotation, independent of layers and pixel content.
struct DocumentCountMarker final {
    std::string id;
    double x = 0, y = 0;
    bool operator==(const DocumentCountMarker&) const = default;
};

// A group owns its ordered, numbered markers and their presentation metadata.
// Marker and group identities are unique within a document. Color is opaque
// ARGB; markerSize and labelSize are screen-space values supplied by its owner.
// Callers serialize access to the document and retain no borrowed pointers.
struct DocumentCountGroup final {
    std::string id, name;
    std::uint32_t colorArgb = 0xff000000U;
    std::uint8_t markerSize = 1, labelSize = 8;
    bool visible = true;
    std::vector<DocumentCountMarker> markers;
    bool operator==(const DocumentCountGroup&) const = default;
};
} // namespace iiSharedCanvas
