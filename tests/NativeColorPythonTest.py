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
    before = canvas.to_bytes()
    canvas.apply_color(encoding, [raster], expected_revision=canvas.snapshot().authorship_revision)
    assert canvas.color_info()['model'] == 'multichannel'
    assert [entry['kind'] for entry in canvas.color_info()['channels']] == ['spot', 'alpha']
    assert canvas.native_color('pixels')['samples'] == samples
    after = canvas.to_bytes()
    with CanvasDocument.from_bytes(after, library=sys.argv[1]) as restored:
        assert restored.color_info()['channels'][0]['name'] == 'Cyan'
        assert restored.native_color('pixels')['samples'] == samples
    canvas.undo()
    assert canvas.to_bytes() == before
    canvas.redo()
    assert canvas.to_bytes() == after
print('NATIVE_COLOR_PYTHON_OK')
