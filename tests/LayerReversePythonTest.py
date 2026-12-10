"""Verify the public Python/C reverse operation and its history contract."""
import sys
sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

with CanvasDocument.raster(2, 2, 0xffff0000, library=sys.argv[1]) as canvas:
    canvas.put_fill("blue", "blue-layer", color=0xff0000ff)
    canvas.put_fill("green", "green-layer", color=0xff00ff00)
    canvas.arrange_layers(["layer", "green-layer"], "reverse")
    assert canvas.pixel(0, 0) == 0xffff0000
    canvas.undo()
    assert canvas.pixel(0, 0) == 0xff00ff00
    canvas.redo()
    assert canvas.pixel(0, 0) == 0xffff0000
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=sys.argv[1]) as restored:
        assert restored.pixel(0, 0) == 0xffff0000
