from pathlib import Path
import re
from statistics import median, quantiles
import sys

output = Path(sys.argv[1])
modes = ["fast", "compat", "oom", "zero", "surface", "teardown", "resize"]
if (output / "api-resize.log").exists():
    modes.append("api-resize")
for mode in modes:
    log = (output / f"{mode}.log").read_text(errors="replace")
    assert not re.search(r"VUID-|Validation Error", log), mode
    b = re.findall(r"RET frame=(\d+) window=B present=0 fence=(\d+) ns=(\d+)", log)
    assert [int(frame) for frame, _, _ in b] == list(range(12)), mode
    assert all(int(fence) == (mode != "compat") for _, fence, _ in b), mode
    times = [int(t) for _, _, t in b]
    intervals = [(right - left) / 1e6 for left, right in zip(times, times[1:])]
    idle = [int(duration) for frame, duration in re.findall(r"RET idle=(-?\d+) ns=(\d+)", log)
            if 0 <= int(frame) < 12]
    if mode == "compat":
        assert len(idle) == 2 and "compatibility wait #2" in log
    elif mode in ("resize", "api-resize"):
        assert not idle and "RET frame=11 window=A" in log
    elif mode == "surface":
        assert len(idle) == 1 and "RET frame=4 window=A present=0" in log
    else:
        assert not idle and "swapchain retirement" in log
        if mode != "oom":
            assert {"4", "5"} <= set(re.findall(r"RET hold=(\d+)", log))
            assert int(re.search(r"RET destroyed=(\d+)", log)[1]) > 5
    if mode == "teardown":
        assert log.count("RET teardown_wait_oom") == 2 and "retrying individual fences" in log
        assert "window retirement deferred" in log
    if mode == "oom":
        assert "RET unqueued=3" in log and "RET frame=4 window=A present=0" in log
    if mode == "zero":
        assert "RET zero=7" in log and "RET frame=7 window=A" not in log
        assert "RET frame=8 window=A present=0" in log
    if mode == "api-resize":
        assert "RET frame=5 window=A" not in log and "RET frame=6 window=A present=0" in log
        assert "RET resize=7 extent=101x67" in log and "extent=81x61" not in log
    p95 = quantiles(intervals, n=20, method="inclusive")[18]
    print(f"PASS {mode} B=12/12 median={median(intervals):.3f}ms p95={p95:.3f}ms max={max(intervals):.3f}ms "
          f"idle={len(idle)} idle_total={sum(idle)/1e6:.3f}ms")
