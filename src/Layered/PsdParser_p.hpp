#pragma once

#include "LayeredDocumentCodec.h"

namespace iiSharedCanvas::layered_detail {

LayeredDocumentImportResult decodePsd(
    std::span<const std::uint8_t> bytes,
    const LayeredDocumentImportOptions &options, bool smartObjectCaches = false);

} // namespace iiSharedCanvas::layered_detail
