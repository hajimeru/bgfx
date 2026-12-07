import struct
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
kind, fault = sys.argv[2:]
data = (root / 'probe.log').read_text(errors='replace')
assert 'invalid-requirements' not in data
assert 'unexpected-copy' not in data
assert 'VUID-' not in data and 'Validation Error' not in data and 'SYNC-HAZARD' not in data
assert re.search(r'BUFFER_TEST original=(\d+) recreated=\1\n', data), data[-2500:]

operations = {
    'create': 'vkCreateBuffer',
    'bind': 'vkBindBufferMemory',
    'allocate': 'vkAllocateMemory',
    'staging': 'vkCreateBuffer(staging)',
    'map': 'vkMapMemory',
}
if not fault.startswith('control'):
    assert f'BUFFER_TEST failure={operations[fault]} result=' in data, fault
    if fault in {'bind', 'allocate'} or (fault in {'staging', 'map'} and kind.startswith('static')):
        assert data.count('BUFFER_TEST destroy-target') == 1, fault
    if fault == 'map':
        assert data.count('BUFFER_TEST destroy-staging') == 1

def pixel(token):
    tga = (root / (token + '.tga')).read_bytes()
    width, height = struct.unpack_from('<HH', tga, 12)
    assert (width, height) == (64, 64)
    start = 18 + tga[0] + (width * (height // 2) + width // 2) * (tga[16] // 8)
    return tuple(reversed(tga[start:start + 3]))

green = (0, 255, 0)
preserve = fault in {'map', 'staging'} and kind.startswith('dedicated')
assert pixel('a-failure') == (green if fault.startswith('control') or preserve else (32, 64, 160)), pixel('a-failure')
assert pixel('a-retry') == green, pixel('a-retry')
unused_storage = 'unused-storage' in kind
assert pixel('b-failure') == (green if unused_storage else (160, 64, 32)), pixel('b-failure')
assert pixel('b-retry') == (green if unused_storage else (160, 64, 33)), pixel('b-retry')
frames = 2
if 'dynamic' in kind and fault in {'map', 'staging', 'control-large'}:
    assert pixel('a-recreate') == green, pixel('a-recreate')
    assert pixel('b-recreate') == (160, 64, 34), pixel('b-recreate')
    frames = 3
for frame in range(frames):
    for window in ('a', 'b'):
        assert data.count(f'BUFFER_TEST present frame={frame} window={window}\n') == 1
