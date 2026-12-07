import re
import sys
from pathlib import Path


mode = sys.argv[1]
log = Path('probe.log').read_text(errors='replace')
assert not re.search(r'Validation Error|VUID-|SYNC-HAZARD|TEXTURE_TEST invalid-', log)
frames = re.split(r'^TEXTURE_TEST frame=[0-2]$', log, flags=re.M)[1:]
assert len(frames) == 3
assert all(sorted(re.findall(r'TEXTURE_TEST present=(\w+)', f)) == ['a', 'b'] for f in frames)
handles = re.findall(r'TEXTURE_TEST handle=(\d+)', log)
assert len(handles) == 3 and len(set(handles)) == 1 and handles[0] != '65535', handles

failures = re.findall(r'TEXTURE_TEST failure=(\w+) result=(-?\d+)', log)
if mode == 'control':
    assert not failures, failures
else:
    call = {'create': 'vkCreateImage', 'allocate': 'vkAllocateMemory'}[mode]
    assert failures and all(failure == (call, '-2') for failure in failures), failures
    assert len(re.findall(rf'\[MXR_BGFX\].*Vulkan fault #[1-9]\d* operation={call} \(texture\) '
                          r'origin=resource error=-2 reason=VK_ERROR_OUT_OF_DEVICE_MEMORY '
                          r'action=reject-resource', frames[1])) == 1
    assert frames[1].count('TEXTURE_TEST destroy-failed-image') == int(mode == 'allocate')


def pixel(path):
    tga = Path(path).read_bytes()
    width = int.from_bytes(tga[12:14], 'little')
    height = int.from_bytes(tga[14:16], 'little')
    assert (width, height) == (80, 60)
    offset = 18 + tga[0] + (width * (height // 2) + width // 2) * (tga[16] // 8)
    return tuple(reversed(tga[offset:offset + 3]))


expected = [(16, 96, 144), (224, 16, 32) if mode == 'control' else (32, 32, 32), (32, 128, 176)]
for i, rgb in enumerate(expected):
    assert pixel(f'main-{i}.tga') == rgb, (i, pixel(f'main-{i}.tga'), rgb)
    assert pixel(f'second-{i}.tga') == (48, 160, 80), (i, pixel(f'second-{i}.tga'))
