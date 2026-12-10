"""Group-mask edits, compositing and persistence share the native contract."""
import sys
sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument

assert hasattr(CanvasDocument, 'set_group_mask'), 'Python group mask API is missing'
assert hasattr(CanvasDocument, 'set_empty_group_anchor'), 'Python empty-group anchor API is missing'
library = sys.argv[1]
with CanvasDocument.raster(2, 2, 0xff808080, library=library) as canvas, \
        CanvasDocument.raster(2, 2, 0xffff0000, library=library) as child:
    canvas.embed(child, 'owned', 'top')
    canvas.set_group('g', 'Group', mode='isolated')
    canvas.assign_group('top', 'g')
    canvas.set_group_mask('g', 2, 2, bytes((0, 64, 128, 255)))
    assert canvas.group_mask_coverage('g', 1, 0) == 64
    assert canvas.group_mask_info('g') == {'origin': (0, 0), 'extent': (2, 2),
                                          'enabled': True, 'inverted': False, 'density': 1.0}
    pixels = canvas.render_display(sampling='nearest')[2]
    assert pixels[0] == 0xff808080 and pixels[3] == 0xffff0000
    encoded = canvas.to_bytes()
    with CanvasDocument.from_bytes(encoded, library=library) as restored:
        assert restored.group_mask_coverage('g', 0, 1) == 128
        assert restored.render_display(sampling='nearest')[2] == pixels
    canvas.undo()
    try:
        canvas.group_mask_coverage('g', 0, 0)
    except RuntimeError:
        pass
    else:
        raise AssertionError('Undo did not remove the group mask')
    canvas.redo()
    assert canvas.group_mask_coverage('g', 1, 1) == 255
    canvas.clear_group_mask('g')
    assert canvas.render_display(sampling='nearest')[2] == [0xffff0000] * 4
    canvas.set_group('empty', 'Object', parent='g')
    canvas.set_empty_group_anchor('empty', 'top')
    anchor = lambda doc: next(g for g in doc.relationships()['groups'] if g['id'] == 'empty')['empty_above_layer']
    assert anchor(canvas) == 'top'
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=library) as restored:
        assert anchor(restored) == 'top'
    canvas.undo()
    assert anchor(canvas) == ''
    canvas.redo()
    assert anchor(canvas) == 'top'
    try:
        canvas.set_empty_group_anchor('empty', 'missing')
    except RuntimeError:
        pass
    else:
        raise AssertionError('An absent anchor must be rejected')
    assert anchor(canvas) == 'top'
with CanvasDocument.raster(2, 1, 0xffffffff, library=library) as canvas:
    canvas.set_mask('layer', 'pixels', linked=False, outside=0, transform=(1, 0, 0, 1, 1, 0))
    width, height, coverage = canvas.render_mask_coverage_region(
        'layer', (-1, 0, 4, 1), max_pixels=4, max_feather_work=100)
    assert (width, height) == (4, 1) and coverage == [0.0, 0.0, 1.0, 1.0]
    try:
        canvas.render_mask_coverage_region('layer', (-1, 0, 4, 1), max_pixels=3, max_feather_work=100)
    except ValueError:
        pass
    else:
        raise AssertionError('Mask region exceeded its caller-owned pixel budget')
with CanvasDocument.raster(2, 2, 0xffffffff, library=library) as canvas:
    canvas.set_group('first', 'First')
    canvas.set_group('second', 'Second')
    canvas.set_empty_group_anchor('first', 'layer')
    canvas.set_empty_group_anchor('second', 'first')
    def anchors(doc):
        return {g['id']: g['empty_above_node'] for g in doc.relationships()['groups']}
    assert anchors(canvas) == {'first': 'layer', 'second': 'first'}
    canvas.arrange_layers(['first'], 'forward')
    assert anchors(canvas) == {'first': 'second', 'second': 'layer'}
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=library) as restored:
        assert anchors(restored) == anchors(canvas)
    canvas.undo()
    assert anchors(canvas) == {'first': 'layer', 'second': 'first'}
    canvas.redo()
    assert anchors(canvas) == {'first': 'second', 'second': 'layer'}
with CanvasDocument.raster(2, 2, 0xff808080, library=library) as canvas, \
        CanvasDocument.raster(2, 2, 0xffff0000, library=library) as child:
    canvas.embed(child, 'owned', 'top')
    canvas.set_group('g', 'Group', mode='isolated')
    canvas.assign_group('top', 'g')
    canvas.set_group_mask('g', 2, 2, bytes((255, 0, 0, 255)))
    canvas.set_group_mask_transform('g', (1, 0, 0, 1, 1, 0))
    assert canvas.group_mask_transform('g') == (1, 0, 0, 1, 1, 0)
    assert canvas.render_display(sampling='nearest')[2] == [0xff808080, 0xffff0000, 0xff808080, 0xff808080]
    canvas.link_layers('g', 'layer')
    assert ['g', 'layer'] in canvas.relationships()['links']
    with CanvasDocument.from_bytes(canvas.to_bytes(), library=library) as restored:
        assert restored.group_mask_transform('g') == (1, 0, 0, 1, 1, 0)
        assert ['g', 'layer'] in restored.relationships()['links']
    canvas.undo()
    assert canvas.relationships()['links'] == []
    canvas.undo()
    assert canvas.group_mask_transform('g') == (1, 0, 0, 1, 0, 0)
    canvas.redo()
    assert canvas.group_mask_transform('g') == (1, 0, 0, 1, 1, 0)
    try:
        canvas.set_group_mask_transform('g', (1, 0, 0, 0, 0, 0))
    except RuntimeError:
        pass
    else:
        raise AssertionError('A singular group mask transform must be rejected')
    assert canvas.group_mask_transform('g') == (1, 0, 0, 1, 1, 0)
print('LAYER_GROUP_MASK_PYTHON_OK')
