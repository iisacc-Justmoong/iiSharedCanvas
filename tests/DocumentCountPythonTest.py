"""Verify count group ownership, history and serialization through Python."""
import sys
sys.path.insert(0,sys.argv[2])
from iisharedcanvas import CanvasDocument

group={"id":"g1","name":"Cells","color_argb":0xff336699,"marker_size":4,"label_size":12,
       "visible":True,"markers":[{"id":"m1","x":2.5,"y":3.0}]}
with CanvasDocument.raster(8,8,0xff123456,library=sys.argv[1]) as canvas:
    pixel=canvas.pixel(2,3)
    canvas.set_count_groups([group])
    assert canvas.count_groups()==[group] and canvas.pixel(2,3)==pixel
    with CanvasDocument.from_bytes(canvas.to_bytes(),library=sys.argv[1]) as restored:
        assert restored.count_groups()==[group] and restored.pixel(2,3)==pixel
    canvas.undo();assert canvas.count_groups()==[]
    canvas.redo();assert canvas.count_groups()==[group]
    invalid=dict(group,marker_size=256)
    try:
        canvas.set_count_groups([invalid])
        raise AssertionError("Invalid marker size accepted")
    except ValueError:
        pass
    duplicate=dict(group,markers=group["markers"]*2)
    try:
        canvas.set_count_groups([duplicate])
        raise AssertionError("Duplicate marker IDs accepted")
    except (ValueError,RuntimeError):
        pass
    assert canvas.count_groups()==[group]
print("DOCUMENT_COUNT_PYTHON_OK")
