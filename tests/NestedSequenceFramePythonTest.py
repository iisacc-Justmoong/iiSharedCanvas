"""Verify child-frame and direct-clip matching through the Python bridge."""
from pathlib import Path
import subprocess
import sys
import tempfile

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

library, nested_driver, directory, media_driver = sys.argv[1], sys.argv[3], Path(sys.argv[4]), sys.argv[5]
directory.mkdir(parents=True, exist_ok=True)
with tempfile.TemporaryDirectory(dir=directory) as temporary:
    nested = Path(temporary) / "nested.iisc"
    media = Path(temporary) / "media.iisc"
    subprocess.run([nested_driver, "--fixture", str(nested)], check=True)
    subprocess.run([media_driver, "--fixture", str(media)], check=True)
    with CanvasDocument.from_bytes(nested.read_bytes(), library=library) as canvas:
        assert canvas.match_nested_sequence_frame("root", "parent", "nested", 3) == [
            {"sequence": "child", "frame": 6, "interpolation": None}]
        assert canvas.match_nested_sequence_frame("root", "parent", "nested", 12) == []
        try:
            canvas.match_nested_sequence_frame("root", "parent", "nested", 3, transition="missing")
        except RuntimeError:
            pass
        else:
            raise AssertionError("Unknown transition authorized a nested frame")
    with CanvasDocument.from_bytes(media.read_bytes(), library=library) as canvas:
        direct = canvas.match_direct_source_frame("sequence", "track", "clip", 3)
        assert len(direct) == 1 and direct[0]["source_frame"] == 3 and direct[0]["path"] == ["clip"]
print("NESTED_SEQUENCE_FRAME_PYTHON_OK")
