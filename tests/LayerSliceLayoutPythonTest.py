"""A Python client receives the same bounded automatic slice geometry."""
import sys

sys.path.insert(0, sys.argv[2])
import iisharedcanvas

assert hasattr(iisharedcanvas, "slice_auto_layout"), "Python slice layout API is missing"
layout = iisharedcanvas.slice_auto_layout
library = sys.argv[1]

assert layout((0, 0, 4, 3), [], maximum_work_items=100, library=library) == [(0, 0, 4, 3)]
result = layout((0, 0, 4, 3), [(1, 1, 2, 1)], maximum_work_items=1000, library=library)
for y in range(3):
    for x in range(4):
        matches = sum(a <= x < a + w and b <= y < b + h for a, b, w, h in result)
        assert matches == (0 if 1 <= x < 3 and y == 1 else 1)
try:
    layout((0, 0, 4, 3), [(1, 1, 2, 1)], maximum_work_items=1, library=library)
except (ValueError, RuntimeError):
    pass
else:
    raise AssertionError("The native geometry budget must be enforced")
print("LAYER_SLICE_LAYOUT_PYTHON_OK")
