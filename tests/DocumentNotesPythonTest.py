"""Exercise document note ownership, serialization and history through Python."""
import sys

sys.path.insert(0,sys.argv[2])
from iisharedcanvas import CanvasDocument

note={"id":"review-1","text":"검토 내용","author":"Reviewer","x":2.5,"y":3.0,"color_argb":0xff336699}
with CanvasDocument.raster(8,8,0xff123456,library=sys.argv[1]) as canvas:
    pixel=canvas.pixel(2,3)
    canvas.set_document_notes([note])
    assert canvas.document_notes()==[note] and canvas.pixel(2,3)==pixel
    encoded=canvas.to_bytes()
    with CanvasDocument.from_bytes(encoded,library=sys.argv[1]) as restored:
        assert restored.document_notes()==[note] and restored.pixel(2,3)==pixel
    canvas.undo()
    assert canvas.document_notes()==[]
    canvas.redo()
    assert canvas.document_notes()==[note]
    invalid=dict(note,id="bad\0id")
    try:
        canvas.set_document_notes([invalid])
        raise AssertionError("A NUL note identity was accepted")
    except ValueError:
        pass
    assert canvas.document_notes()==[note]
print("DOCUMENT_NOTES_PYTHON_OK")
