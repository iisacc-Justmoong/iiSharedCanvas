"""Exercise native multichannel ownership, serialization and Python history."""
import sys

sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

profile = bytearray(132)
profile[3] = 132
profile[36:40] = b'acsp'
channels = [dict(kind='spot', name='Cyan', lab=[55, -30, -40], curve=[[0, 0], [1, 1]]),
            dict(kind='alpha', name='Selection')]
encoding = dict(model='multichannel', depth=16, working_id='working', preview_id='preview',
                working_profile=profile, preview_profile=profile, channels=channels)
samples = bytes((0x34, 0x12, 0xab, 0xcd))
raster = dict(id='pixels', width=1, height=1, preview=[0xff123456], samples=samples, alpha=False)
with CanvasDocument.raster(1, 1, 0xff123456, library=sys.argv[1]) as canvas:
    before_color = canvas.color_info()
    before_preview = canvas.raster_preview('pixels')
    before_revision = canvas.snapshot().authorship_revision
    canvas.apply_color(encoding, [raster], expected_revision=canvas.snapshot().authorship_revision)
    applied_color = canvas.color_info()
    applied_preview = canvas.raster_preview('pixels')
    assert applied_color['model'] == 'multichannel'
    assert [entry['kind'] for entry in applied_color['channels']] == ['spot', 'alpha']
    assert canvas.native_color('pixels')['samples'] == samples
    assert canvas.snapshot().authorship_revision == before_revision + 1
    after = canvas.to_bytes()
    with CanvasDocument.from_bytes(after, library=sys.argv[1]) as restored:
        assert restored.color_info()['channels'][0]['name'] == 'Cyan'
        assert restored.native_color('pixels')['samples'] == samples
    canvas.undo()
    assert canvas.color_info() == before_color
    assert canvas.raster_preview('pixels') == before_preview
    assert canvas.snapshot().authorship_revision == before_revision + 2
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=sys.argv[1]) as undone:
        assert undone.color_info() == before_color
        assert undone.raster_preview('pixels') == before_preview
        assert undone.snapshot().authorship_revision == before_revision + 2
    canvas.redo()
    assert canvas.color_info() == applied_color
    assert canvas.raster_preview('pixels') == applied_preview
    assert canvas.native_color('pixels')['samples'] == samples
    assert canvas.snapshot().authorship_revision == before_revision + 3
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=sys.argv[1]) as redone:
        assert redone.color_info() == applied_color
        assert redone.raster_preview('pixels') == applied_preview
        assert redone.native_color('pixels')['samples'] == samples
        assert redone.snapshot().authorship_revision == before_revision + 3
print('NATIVE_COLOR_PYTHON_OK')
