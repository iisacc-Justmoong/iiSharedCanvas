"""Python group vector-mask calls own history and survive the IISC codec."""
import sys
sys.path.insert(0, sys.argv[2])
from iisharedcanvas import CanvasDocument, LayerLocks
library = sys.argv[1]
with CanvasDocument.raster(4, 2, 0xffff0000, library=library) as doc:
    doc.put_vector('vector', 'shape', [('M', 0, 0), ('L', 2, 0), ('L', 2, 2), ('L', 0, 2), ('Z',)], color=0xffffffff)
    doc.set_group('group', 'Group')
    doc.assign_group('layer', 'group')
    doc.assign_group('shape', 'group')
    doc.set_group_vector_mask('group', 'vector')
    state = lambda canvas: next(g for g in canvas.relationships()['groups'] if g['id'] == 'group')
    assert state(doc)['has_vector_mask'] and state(doc)['vector_mask_asset'] == 'vector'
    pixels = doc.render_display(sampling='nearest')[2]
    assert pixels[0] >> 24 and not pixels[3] >> 24
    with CanvasDocument.from_bytes(doc.to_bytes(), library=library) as reopened:
        assert state(reopened)['has_vector_mask'] and reopened.render_display(sampling='nearest')[2] == pixels
    doc.undo()
    assert not state(doc)['has_vector_mask']
    doc.redo()
    assert state(doc)['has_vector_mask']
    doc.set_layer_lock('group', LayerLocks.PIXELS, group=True)
    try:
        doc.set_group_vector_mask('group', None)
    except RuntimeError:
        pass
    else:
        raise AssertionError('Pixel-locked group accepted a vector mask edit')
print('GROUP_VECTOR_MASK_PYTHON_OK')
