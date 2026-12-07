import re
import sys
from pathlib import Path


case, filename = sys.argv[1:]
workload, mode = case.split('-')
log = Path(filename).read_text(errors='replace')
assert not re.search(r'Validation Error|VUID-|SYNC-HAZARD|DESC_TEST invalid-', log)
assert 'DESC_TEST live-pools=0\n' in log
frames = re.split(r'^DESC_TEST frame=[0-3]$', log, flags=re.M)[1:]
assert len(frames) == 4
command = {'graphics': 'draw', 'compute': 'dispatch', 'text': 'draw-indexed'}[workload]
executed = [frame.count(f'DESC_TEST {command}\n') for frame in frames]
cold = mode in ('shader', 'layout') or (workload == 'compute' and mode == 'pipeline')
assert executed == [int(not cold), int(mode in ('control', 'pool', 'fragmented', 'reuse', 'reset', 'cache')), 1, 1], executed
assert all(frame.count('DESC_TEST present=0\n') == 2 for frame in frames)

if mode in ('other', 'reuse', 'limit'):
    result = '-1000069000' if mode == 'limit' else '-1'
    detected = re.findall(r'Vulkan fault #([1-9]\d*) operation=vkAllocateDescriptorSets origin=descriptor '
                          rf'error={result} \S+ action=skip-command', frames[1])
    assert len(detected) == 1, detected
    recovery_frame = frames[1 if mode == 'reuse' else 2]
    assert f'Vulkan fault #{detected[0]} operation=vkAllocateDescriptorSets origin=descriptor action=recovered' in recovery_frame

failed_frame = frames[1]
faults = re.findall(r'DESC_TEST fault=(\w+) result=(-?\d+)', failed_frame)
if mode == 'limit':
    assert len(faults) > 64 and all(fault == ('allocate', '-1000069000') for fault in faults)
    assert failed_frame.count('DESC_TEST pool=0') == 63
else:
    expected = {
        'control': [],
        'pool': [('allocate', '-1000069000')],
        'fragmented': [('allocate', '-12')],
        'create': [('allocate', '-1000069000'), ('create', '-2')],
        'retry': [('allocate', '-1000069000'), ('allocate', '-1')],
        'other': [('allocate', '-1')],
        'reuse': [('allocate', '-1')],
        'reset': [('reset', '-13')],
        'shader': [('shader', '-1')],
        'layout': [('layout', '-1')],
        'pipeline': [('pipeline', '-1')],
        'cache': [('cache', '-1')],
    }
    assert faults == expected[mode], faults
    assert failed_frame.count('DESC_TEST pool=0') == int(mode in ('pool', 'fragmented', 'retry', 'reset'))

def pixel(filename):
    tga = Path(filename).read_bytes()
    width = int.from_bytes(tga[12:14], 'little')
    height = int.from_bytes(tga[14:16], 'little')
    offset = 18 + tga[0] + (width * (height // 2) + width // 2) * (tga[16] // 8)
    assert (width, height) == (80, 60)
    return tuple(reversed(tga[offset:offset + 3]))

if workload == 'graphics':
    for frame in range(4):
        visible = executed[frame] and not (mode == 'reuse' and frame == 1)
        expected = (76, 153, 230) if visible else (32, 32, 32)
        observed = pixel(f'{mode}-graphics-{frame}.tga')
        assert all(abs(value - target) <= 1 for value, target in zip(observed, expected)), observed
    if mode == 'reuse':
        observed = pixel('reuse-secondary.tga')
        assert all(abs(value - target) <= 1 for value, target in zip(observed, (76, 153, 230))), observed
