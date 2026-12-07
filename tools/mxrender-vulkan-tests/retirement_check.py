from pathlib import Path
import re
from statistics import median, quantiles
import sys

output = Path(sys.argv[1])
modes = sys.argv[2:]
if not modes:
    modes = ["fast", "compat", "oom", "zero", "surface", "teardown", "resize"]
    optional = ["api-resize", "query", "query-pressure", "close", "close-compat",
                "close-replace", "close-reopen", "fence-oom"]
    modes.extend(mode for mode in optional if (output / f"{mode}.log").is_file())
for mode in modes:
    log = (output / f"{mode}.log").read_text(errors="replace")
    assert not re.search(r"VUID-|Validation Error", log), mode
    b = re.findall(r"RET frame=(\d+) window=B present=0 fence=(\d+) ns=(\d+)", log)
    assert [int(frame) for frame, _, _ in b] == list(range(12)), mode
    assert all(int(fence) == (mode not in ("compat", "close-compat")) for _, fence, _ in b), mode
    times = [int(t) for _, _, t in b]
    intervals = [(right - left) / 1e6 for left, right in zip(times, times[1:])]
    idle = [int(duration) for frame, duration in re.findall(r"RET idle=(-?\d+) ns=(\d+)", log)
            if 0 <= int(frame) < 12]
    if mode == "compat":
        assert len(idle) == 2 and "compatibility wait #2" in log
    elif mode.startswith("close"):
        assert "RET frame=4 window=A present=0" in log and "RET frame=5 window=A" not in log
        if mode != "close-compat":
            assert not idle, "closing A waited for the whole device while B was active"
            assert {"5", "6"} <= set(re.findall(r"RET hold=(\d+)", log)), mode
            destroyed = int(re.search(r"RET destroyed=(\d+)", log)[1])
            assert destroyed > 6, mode
            if mode.startswith("close-re"):
                replaced = int(re.search(r"RET replacement=(\d+)", log)[1])
                assert f"RET frame={replaced} window=A present=0" in log
                if mode == "close-replace":
                    assert replaced == 6 and replaced < destroyed, mode
                else:
                    assert replaced > destroyed, mode
        else:
            assert len(idle) == 1, mode
    elif mode in ("query", "query-pressure"):
        assert not idle and "RET frame=11 window=A present=0" in log, mode
        assert "RET query_wait=" not in log, "timer or occlusion issued a blocking query copy"
        assert re.search(r"RET query_poll=\d+ result=1", log), mode
        assert "RET query_poll=5 result=-1 type=timer" in log, mode
        faults = dict((kind, fault) for fault, kind in re.findall(
            r"Vulkan fault #(\d+) operation=vkGetQueryPoolResults origin=query error=-1 reason=VK_ERROR_OUT_OF_HOST_MEMORY type=(\w+) [^\n]*action=drop-sample",
            log,
        ))
        assert "timer" in faults, mode
        if mode == "query":
            assert "RET query_poll=5 result=-1 type=occlusion" in log, mode
            assert "occlusion" in faults, mode
            assert "RET conditional query_visible=0 correct=1" in log, mode
            assert "RET conditional query_visible=1 correct=1" in log, mode
        else:
            counts = re.findall(r"RET pressure=(\d+) queries=(\d+) draws=(\d+)", log)
            assert any(0 <= int(f) <= 3 and 0 <= int(q) < int(draws) == 256 for f, q, draws in counts), counts
            assert counts[-1][1:] == ("1", "1"), counts
        samples = re.findall(r"RET query_frame=(\d+) result=(\d+) gpu=(\d+)", log)
        assert samples[0][1:] == ("2", "0") and samples[-1][1] == "1" and int(samples[-1][2]) > 0, samples
        for kind, fault in faults.items():
            assert re.search(rf"Vulkan fault #{fault} operation=vkGetQueryPoolResults origin=query type={kind} [^\n]*action=recovered", log), (mode, kind)
    elif mode == "fence-oom":
        assert not idle and "RET create_present_fence=3 result=-1" in log, mode
        assert "RET frame=3 window=A" not in log and "RET frame=4 window=A present=0" in log, mode
        fault = re.search(r"Vulkan fault #(\d+) operation=vkCreateFence origin=present-fence error=-1 [^\n]*action=skip-present", log)
        assert fault, "present-fence allocation failure lost the VkResult and Vulkan call"
        assert re.search(rf"Vulkan fault #{fault[1]} operation=vkQueuePresentKHR origin=present-fence [^\n]*action=recovered", log), mode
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
