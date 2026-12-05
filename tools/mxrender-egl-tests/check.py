import json
import os
from pathlib import Path
import re
import struct
import subprocess
import sys

output = Path(sys.argv[1])
cases = sys.argv[2:] or [
    "timer", "timer-control", "occlusion", "occlusion-control", "occlusion-reuse", "resize",
    "resize-control", "resize-flip-after", "screenshot", "screenshot-control", "msaa", "last-msaa-blit",
]
if "msaa" in cases:
    cases = ["msaa-control", *[case for case in cases if case != "msaa-control"]]

def tga_center(path):
    pixels = path.read_bytes()
    width = int.from_bytes(pixels[12:14], "little")
    height = int.from_bytes(pixels[14:16], "little")
    offset = 18 + pixels[0] + ((height // 2) * width + width // 2) * (pixels[16] // 8)
    return tuple(pixels[offset:offset + 3][::-1])

failures = 0
for case in cases:
    directory = output / case
    directory.mkdir()
    env = dict(os.environ)
    if case.startswith(("resize", "screenshot", "msaa", "last-msaa-blit")):
        env["LD_PRELOAD"] = str(output / "trace.so")
    if case.startswith("fault-"):
        env["LD_PRELOAD"] = str(output / "fault.so")
        env.pop("MXR_EGL_TEST_FAULT", None)
        if case != "fault-control":
            env["MXR_EGL_TEST_FAULT"] = case.split("-")[1]
        if case == "fault-label-pending":
            env["MXR_EGL_TEST_FAULT"] = "labelpending"
        if case.endswith("-repeat"):
            env["MXR_EGL_TEST_REPEAT"] = "1"
        if case.endswith("-strict"):
            env["BGFX_EGL_GL_STRICT"] = "1"
        if case.endswith("-precise"):
            env["BGFX_EGL_GL_PRECHECK_VIEW"] = "1"
            env["BGFX_EGL_GL_PRECHECK_WINDOW"] = "0"
    try:
        result = subprocess.run(
            [output / "probe", case], cwd=directory, env=env, timeout=12,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        log = result.stdout.decode(errors="replace")
        (directory / "probe.log").write_text(log)
        last_present = {}
        for frame, window in re.findall(r"FAULT present frame=(\d+) window=(\d+)", log):
            last_present[window] = int(frame)
        result_path = directory / "result.json"
        result_path.write_text(json.dumps({
            "exit": result.returncode, "lastPresent": last_present,
            "pixel": {path.name: tga_center(path) for path in directory.glob("*.tga")
                      if path.stat().st_size > 18},
        }, indent=2) + "\n")
        if case == "fallback-large":
            assert result.returncode == 0 and len(log.splitlines()) == 1
            address = 0x761234ABCDEF & ((1 << (struct.calcsize("P") * 8)) - 1)
            assert rf"large diagnostic 0x{address:x} \0 after-null " in log and "truncated=1" in log
            assert log.count("[MXR_BGFX]") == 1
            print(f"PASS {case}")
            continue
        if case in ("fallback-log", "fallback-fatal"):
            fatal = case == "fallback-fatal"
            assert (result.returncode != 0) == fatal
            lines = log.splitlines()
            assert len(lines) == 1 and lines[0].count("[MXR_BGFX]") == 1
            assert lines[0].startswith("[MXR_BGFX] event=" + ("fatal" if fatal else "bgfx_fallback"))
            assert "100% {raw}" in lines[0] and r"\r\nsecond line" in lines[0]
            print(f"PASS {case}")
            continue
        if case == "fault-init":
            assert result.returncode == 0 and "CHECK failed init returned to caller" in log, "init did not return safely"
            assert "EGL GL fault" in log and "action=reject-initialization" in log
            print(f"PASS {case}")
            continue
        if case in ("fault-timeralloc-strict", "fault-occalloc-strict"):
            assert result.returncode != 0 and "CHECK main" not in log
            assert re.search(r"BGFX FATAL .*glGenQueries.*GL_INVALID_OPERATION", log)
            print(f"PASS {case}")
            continue
        assert "CHECK main" in log, "failed to initialize OpenGL/EGL"
        data = log.split("CHECK main", 1)[1]
        if case.endswith("-strict"):
            assert result.returncode != 0 and "BGFX FATAL" in data
            assert ("EGL" in data if case in ("fault-mainrestore-strict", "fault-sidesurface-strict") else "GL_INVALID_OPERATION" in data)
            print(f"PASS {case}")
            continue
        assert result.returncode == 0, next(
            (line for line in data.splitlines() if "BGFX FATAL" in line or line.startswith(("CHECK resolved pixel", "CHECK conditional draws"))),
            f"process exited {result.returncode}",
        )
        assert "CHECK finished" in data
        if case == "fallback-after":
            entries = [entry for entry in data.splitlines() if "after callback: 88% {teardown}" in entry]
            assert len(entries) == 1 and entries[0].startswith("[MXR_BGFX] event=bgfx_fallback ")
            assert entries[0].count("[MXR_BGFX]") == 1

        if case.startswith("fault-"):
            a, b = re.search(r"FAULT windows A=(\d+) B=(\d+)", data).groups()
            first_frame = set(re.findall(r"FAULT present frame=1 window=(\d+)", data))
            if case == "fault-label-pending":
                assert "FAULT injected operation=labelpending" in data
                fault = re.search(r"EGL GL fault #(\d+) error=0x502 .*origin=pending phase=resource-annotation", data)
                assert fault and f"EGL GL fault #{fault[1]} action=skip-frame" in data
                assert "operation=glObjectLabel" not in data and "action=drop-annotation" not in data
                assert not first_frame and last_present[a] == 4 and last_present[b] == 4
            elif case in ("fault-timerpool", "fault-occpool", "fault-timeralloc", "fault-occalloc", "fault-marker", "fault-label"):
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-a.tga") == (48, 192, 64)
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                if case.endswith("pool"):
                    last = 520 if case == "fault-timerpool" else 260
                    assert last_present[a] >= last and last_present[b] >= last
                    assert "CHECK blocking query read while unavailable" not in data
                    assert "CHECK reused unavailable query" not in data
                    if case == "fault-timerpool":
                        assert "CHECK CPU frame and view timing" in data and "CHECK GPU timing resumed" in data
                    else:
                        assert "CHECK both conditional draws" in data and "CHECK occlusion resumed" in data
                elif case.endswith("alloc"):
                    assert "CHECK partial query allocation cleaned up" in data
                    assert "operation=glGenQueries" in log and "action=disable-query-pool" in log
                    if case == "fault-timeralloc":
                        assert "CHECK CPU frame and view timing" in data
                else:
                    call = "glInsertEventMarker" if case == "fault-marker" else "glObjectLabel"
                    assert f"FAULT injected operation={case.split('-')[1]}" in data
                    assert re.search(rf"operation={call}.*origin=call", data)
                    assert "action=drop-annotation" in data
            elif case in ("fault-control", "fault-query", "fault-timer", "fault-post"):
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-a.tga") == (48, 192, 64)
                if case != "fault-control":
                    assert "FAULT injected" in data and "EGL GL fault" in data
                    expected_action = "action=retry-fbo-delete" if case == "fault-post" else "action=drop-query"
                    assert expected_action in data
            elif case.startswith("fault-lost"):
                assert "FAULT injected operation=lost" in data
                assert "action=retire-device" in data
                assert "CHECK device-lost fallback is Noop" in data
                assert not re.search(r"FAULT present frame=[2-4] window=", data)
            elif case == "fault-bind-flip-before":
                assert "FAULT injected operation=bind" in data
                assert "action=skip-window-output" in data
                assert f"FAULT present frame=2 window={a}" not in data
                assert f"FAULT present frame=2 window={b}" in data
                assert f"FAULT present frame=3 window={a}" in data
                assert not (directory / "fault-a.tga").exists()
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
            elif case == "fault-download":
                assert "FAULT injected operation=download" in data
                assert "operation=glGetTexImage" in data and "action=discard-readback" in data
                assert re.search(r"NOTICE .*readback=0x[0-9a-f]+", data)
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-a.tga") == (48, 192, 64)
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
            elif case.startswith("fault-side"):
                assert f"FAULT injected operation={case.split('-')[1]}" in data
                assert "action=reject-window-create" in data
                assert "action=retire-device" not in data
                assert a not in first_frame
                if case != "fault-siderestore":
                    assert b in first_frame and tga_center(directory / "fault-b.tga") == (224, 64, 16)
                assert tga_center(directory / "side-restored.tga") == (48, 192, 64)
                assert not (directory / "fault-a.tga").exists()
                assert data.count("FAULT candidate-destroy surface") == (case != "fault-sidesurface")
                assert data.count("FAULT candidate-destroy context") == (case in ("fault-sidebind", "fault-siderestore"))
            elif case.startswith("fault-mainrestore") or case in ("fault-mainshot", "fault-mainresources"):
                assert data.count("attempt=") == (8 if case == "fault-mainresources" else 2)
                assert "action=retire-device" not in data, "temporary EGL main bind retired the renderer"
                assert "action=resume-main-bind" in data
                assert "CHECK main renderer frame=2 name=OpenGL" in data
                assert tga_center(directory / "restored-a.tga") == (48, 192, 64)
                assert tga_center(directory / "restored-b.tga") == (224, 64, 16)
                assert len(re.findall(r"NOTICE .*readback=0x[0-9a-f]+", data)) == 1
                if case == "fault-mainresources":
                    assert "CHECK deferred upload completed once with original pixels" in data
            elif case in ("fault-main", "fault-resolve"):
                assert "FAULT injected" in data and "action=skip-main-output" in data
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                assert not (directory / "fault-main-target.tga").exists()
            elif case in ("fault-copy", "fault-pre"):
                assert f"FAULT injected operation={case.split('-')[1]}" in data
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-a.tga") == (48, 192, 64)
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                if case == "fault-pre":
                    assert "action=discard-readback" in data
            elif case == "fault-rtt":
                assert "FAULT injected operation=rtt" in data
                assert "action=skip-dependent-blit" in data
                assert all(f"FAULT present frame={n} window={b}" in data for n in range(1, 5))
                assert re.search(rf"FAULT present frame=[34] window={a}", data)
                assert re.search(rf"FAULT present frame=[34] window={b}", data)
                assert not (directory / "fault-a.tga").exists()
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
            elif case == "fault-shotlost":
                assert "FAULT injected operation=shotlost" in data
                assert "phase=screenshot-make-current action=retire-device" in data
                assert "CHECK device-lost fallback is Noop" in data
                assert not (directory / "fault-a.tga").exists()
                assert not (directory / "fault-b.tga").exists()
                assert not first_frame
            elif case == "fault-shotbind":
                assert "FAULT injected operation=shotbind" in data
                assert "phase=screenshot operation=eglMakeCurrent" in data
                assert "action=discard-screenshot" in data
                assert not (directory / "fault-a.tga").exists()
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                assert a in first_frame and b in first_frame
            elif case == "fault-viewbind":
                assert "FAULT injected operation=viewbind" in data and "operation=eglMakeCurrent" in data
                assert a not in first_frame and b in first_frame
                assert f"FAULT present frame=2 window={a}" in data
                assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
            elif case in ("fault-interval", "fault-interval-resize"):
                assert "FAULT injected operation=interval" in data and "eglSwapInterval" in data
                assert a in first_frame and b in first_frame
                assert tga_center(directory / "fault-a.tga") == (48, 192, 64)
            elif case in ("fault-present", "fault-present-repeat"):
                assert "FAULT injected operation=present" in data
                assert "action=skip-present" in data and "action=resume-present" in data
                if case.endswith("-repeat"):
                    assert data.count("FAULT injected operation=present") == 5
                    for frame in range(1, 6):
                        assert f"FAULT present frame={frame} window={a}" not in data
                        assert f"FAULT present frame={frame} window={b}" in data
                    assert f"FAULT present frame=6 window={a}" in data
                    assert tga_center(directory / "repeat-a-six.tga") == (48, 192, 64)
                    assert "pause-window" not in data
                else:
                    assert a not in first_frame and b in first_frame
                    assert re.search(rf"FAULT present frame=[2-4] window={a}", data)
            else:
                assert "FAULT injected" in data
                assert "EGL GL fault" in data
                assert not (directory / "fault-a.tga").exists()
                if case in ("fault-bind", "fault-draw", "fault-bind-repeat", "fault-read"):
                    assert re.search(rf"NOTICE .*window={a} generation=[1-9]\d* shot=fault-a", data)
                if case.startswith(("fault-bind", "fault-draw")):
                    assert a not in first_frame
                    if case.endswith("-repeat"):
                        assert tga_center(directory / "repeat-a-six.tga") == (48, 192, 64)
                        assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                        assert all(tga_center(directory / f"repeat-b-{n}.tga") == (224, 64, 15 + n) for n in range(2, 7))
                        assert data.count("FAULT injected") == 5
                        assert not re.search(rf"FAULT present frame=[1-5] window={a}", data)
                        assert f"FAULT present frame=6 window={a}" in data
                        assert all(f"FAULT present frame={n} window={b}" in data for n in range(1, 7))
                    else:
                        assert re.search(rf"FAULT present frame=[2-4] window={a}", data)
                if case == "fault-pre":
                    assert "action=discard-readback" in data
                    assert re.search(r"NOTICE .*readback=0x[0-9a-f]+", data)
                if case == "fault-bind-precise":
                    assert "origin=call phase=window-view" in data
                if case == "fault-pending":
                    assert "origin=pending phase=submit-entry" in data
                if case not in ("fault-pre", "fault-pending", "fault-resolve", "fault-main", "fault-compute", "fault-copy"):
                    assert b in first_frame
                    assert tga_center(directory / "fault-b.tga") == (224, 64, 16)
                else:
                    assert a not in first_frame and b not in first_frame
                    assert re.search(rf"FAULT present frame=[2-4] window={b}", data)
        else:
            assert "GL_INVALID_" not in data and "GL_FRAMEBUFFER_INCOMPLETE" not in data
        main = re.search(r"^ context=(\S+)", data)[1]
        for context, fbo in re.findall(r"PROBE FBO (?:gen|bind|delete) context=(\S+) id=(\d+)", data):
            assert context == main, f"FBO {fbo} used in {context}, expected {main}"
        if case == "screenshot":
            assert tga_center(directory / "window-shot.tga") == (48, 192, 64)
            assert tga_center(directory / "second-shot.tga") == (224, 64, 16)
        if case == "msaa":
            # The default surface may be sRGB. Compare to the same renderer
            # with the MSAA backbuffer exercised without a secondary window.
            reference = tga_center(output / "msaa-control" / "msaa-main-shot.tga")
            assert reference not in ((0, 0, 0), (224, 64, 16))
            assert tga_center(directory / "msaa-main-shot.tga") == reference
            assert tga_center(directory / "msaa-window-shot.tga") == (224, 64, 16)
        print(f"PASS {case}")
    except subprocess.TimeoutExpired as error:
        (directory / "probe.log").write_bytes(error.stdout or b"")
        print(f"FAIL {case}: {error}")
        failures += 1
    except (AssertionError, OSError, TypeError) as error:
        print(f"FAIL {case}: {error}")
        failures += 1

sys.exit(bool(failures))
