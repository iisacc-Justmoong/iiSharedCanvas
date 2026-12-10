"""Python slice operations share native validation, history and persistence."""
import sys

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

for name in ("add_layer_slice", "remove_layer_slice", "clear_layer_slices"):
    assert hasattr(CanvasDocument, name), f"Python slice API is missing: {name}"

library = sys.argv[1]
with CanvasDocument.raster(2, 2, 0xff808080, library=library) as canvas, \
        CanvasDocument.raster(2, 2, 0xffff0000, library=library) as child:
    canvas.embed(child, "owned", "top")
    pixels = canvas.render_display(sampling="nearest")[2]
    canvas.add_layer_slice("s1", "layer")
    canvas.add_layer_slice("s2", "top")
    expected = [{"id": "s1", "layer": "layer"}, {"id": "s2", "layer": "top"}]
    assert canvas.relationships()["slices"] == expected
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=library) as restored:
        assert restored.relationships()["slices"] == expected
    try:
        canvas.add_layer_slice("s3", "top")
    except RuntimeError:
        pass
    else:
        raise AssertionError("A second slice for the same layer must be rejected")
    assert canvas.relationships()["slices"] == expected
    canvas.remove_layer_slice("s1")
    assert canvas.relationships()["slices"] == expected[1:]
    assert canvas.render_display(sampling="nearest")[2] == pixels
    canvas.undo()
    assert canvas.relationships()["slices"] == expected
    canvas.clear_layer_slices()
    assert canvas.relationships()["slices"] == []
    assert canvas.render_display(sampling="nearest")[2] == pixels
    canvas.undo()
    assert canvas.relationships()["slices"] == expected
    canvas.redo()
    assert canvas.relationships()["slices"] == []

print("LAYER_BASED_SLICE_PYTHON_OK")
