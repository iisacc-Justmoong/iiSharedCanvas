"""Exercise text-source ownership, persistence and history through Python."""
import sys

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

with CanvasDocument.raster(4, 4, 0xffffffff, library=sys.argv[1]) as canvas:
    canvas.put_text_layer("text", "type", text="한글", font_family="Pretendard", font_size=18.5,
                          color=0xff123456, extent=(2, 2), pixels=[0x80123456] * 4, maximum_pixels=4)
    assert canvas.text_source("text")["text"] == "한글"
    assert canvas.pixel(0, 0) != 0xffffffff
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=sys.argv[1]) as restored:
        assert restored.text_source("text")["font_size"] == 18.5
    canvas.undo()
    try:
        canvas.text_source("text")
        raise AssertionError("Undo retained the text asset")
    except RuntimeError:
        pass
    canvas.redo()
    assert canvas.text_source("text")["font_family"] == "Pretendard"
