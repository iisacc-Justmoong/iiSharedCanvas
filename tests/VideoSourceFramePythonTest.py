"""Python planning, atomic edits, persistence and undo share the native contract."""
import subprocess
import sys

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

assert hasattr(CanvasDocument, "plan_video_source_frame"), "Python video planning API is missing"
assert hasattr(CanvasDocument, "edit_video_source_frame"), "Python video edit API is missing"
document = subprocess.check_output([sys.argv[3]])
with CanvasDocument.from_bytes(document, library=sys.argv[1]) as canvas:
    assert canvas.plan_video_source_frame("video", "insert_blank", 3, maximum_entries=32) == {
        "frames": [0, None, 0, 1, 1, 2, 2], "range": [2, 8], "timeline_frame_count": 9}
    assert canvas.render_display(frame=3, sampling="nearest")[2] == [0xffff0000]
    canvas.edit_video_source_frame("video", "insert_blank", 3, maximum_entries=32)
    assert canvas.render_display(frame=3, sampling="nearest")[2] == [0xff000000]
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=sys.argv[1]) as restored:
        assert restored.render_display(frame=3, sampling="nearest")[2] == [0xff000000]
        assert restored.render_display(frame=8, sampling="nearest")[2] == [0xff0000ff]
    canvas.undo()
    assert canvas.render_display(frame=3, sampling="nearest")[2] == [0xffff0000]
    canvas.redo()
    assert canvas.render_display(frame=3, sampling="nearest")[2] == [0xff000000]
    for operation, frame, budget in (("duplicate", 3, 2), ("remove", 1, 32)):
        prior = canvas.to_bytes()
        try:
            canvas.edit_video_source_frame("video", operation, frame, maximum_entries=budget)
        except RuntimeError:
            pass
        else:
            raise AssertionError("Invalid video edit must fail")
        assert canvas.to_bytes() == prior
    try:
        canvas.plan_video_source_frame("video", "unknown", 3)
    except ValueError:
        pass
    else:
        raise AssertionError("Unknown operations must fail before native invocation")
print("VIDEO_SOURCE_FRAME_PYTHON_OK")
