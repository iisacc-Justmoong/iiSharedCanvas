"""PSD exchange keeps strict import and discloses explicit Smart Object conversion."""

import sys

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

library = sys.argv[1]
with CanvasDocument.raster(4, 3, 0xFF224466, library=library) as drawing:
    drawing.put_vector("vector", "vector-layer", [("M", 0, 0), ("L", 3, 0),
                                                    ("L", 3, 2), ("Z",)], color=0xFFFF8040)
    expected = drawing.slice((0, 0, 4, 3))
    psd, warnings = drawing.to_psd()
    assert psd.startswith(b"8BPS") and any("Smart Object" in item for item in warnings)
    try:
        CanvasDocument.from_psd(psd, library=library)
        raise AssertionError("strict import accepted a Smart Object as editable")
    except ValueError:
        pass
    restored, warnings = CanvasDocument.from_psd(psd, smart_object_caches=True, library=library)
    with restored:
        assert any("raster" in item for item in warnings)
        assert restored.slice((0, 0, 4, 3)) == expected

print("PSD_COMPATIBILITY_PYTHON_OK")
