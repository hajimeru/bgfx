import re
import sys
from collections import defaultdict
from pathlib import Path


def check(mode, report):
    terminal = {'end', 'lost', 'submit-repeat'}
    resize = {'semaphore-first', 'semaphore-second', 'attachment', 'framebuffer'}
    injected = {
        'submit': ('vkQueueSubmit', -1),
        'submit-repeat': ('vkQueueSubmit', -1),
        'end': ('vkEndCommandBuffer', -1),
        'lost': ('vkQueueSubmit', -4),
        'semaphore-first': ('vkCreateSemaphore', -1),
        'semaphore-second': ('vkCreateSemaphore', -1),
        'attachment': ('vkCreateImage', -1),
        'framebuffer': ('vkCreateFramebuffer', -1),
        'shot-buffer': ('vkCreateBuffer', -1),
        'shot-map': ('vkMapMemory', -5),
    }
    if mode in injected:
        call, code = injected[mode]
        assert report.count(f'VK_TEST failure={call} result={code}\n') == (2 if mode == 'submit-repeat' else 1)
    else:
        assert 'VK_TEST failure=' not in report
    assert 'wait_on_unsubmitted_fence' not in report
    assert ' fatal=' not in report
    assert 'Validation Error' not in report
    assert 'SYNC-HAZARD' not in report

    presents = defaultdict(list)
    submissions = defaultdict(int)
    frame = None
    for line in report.splitlines():
        if match := re.fullmatch(r'VK_TEST frame=(\d+)', line):
            frame = int(match[1])
        elif line.startswith('VK_TEST renderer='):
            frame = None
        elif match := re.fullmatch(r'VK_TEST present=0 surface=(\d+)', line):
            presents[frame].append(int(match[1]))
        elif line == 'VK_TEST submit=success':
            submissions[frame] += 1

    assert len(re.findall(r'^VK_TEST frame=', report, re.M)) == 8
    for frame in range(8):
        expected = [1, 2]
        if mode in terminal and frame >= 3:
            expected = []
        if (mode in resize or mode == 'shot-unreadable') and frame == 3:
            expected = [2]
        assert sorted(presents[frame]) == expected, (frame, presents[frame])
    if mode == 'submit':
        assert submissions[3] == 1
    elif mode in terminal:
        assert submissions[3] == 0
    assert f'VK_TEST renderer={"Noop" if mode in terminal else "Vulkan"}' in report

    if mode.startswith('shot-'):
        result = 'success' if mode in {'shot-ok', 'shot-duplicate'} else 'failed'
        assert re.findall(r'^VK_TEST shot=test-shot result=(\S+)$', report, re.M) == [result]
        if mode == 'shot-duplicate':
            assert report.count('VK_TEST shot=duplicate-shot result=failed\n') == 1


if __name__ == '__main__':
    check(sys.argv[1], Path(sys.argv[2]).read_text(errors='replace'))
