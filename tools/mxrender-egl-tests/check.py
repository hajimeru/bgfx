import os
from pathlib import Path
import re
import subprocess
import sys

output = Path(sys.argv[1])
cases = sys.argv[2:] or [
    "timer", "timer-control", "occlusion", "occlusion-control", "resize",
    "resize-control", "resize-flip-after", "screenshot", "screenshot-control", "msaa",
]
failures = 0
for case in cases:
    directory = output / case
    directory.mkdir()
    env = dict(os.environ)
    if case.startswith(("resize", "screenshot", "msaa")):
        env["LD_PRELOAD"] = str(output / "trace.so")
    try:
        result = subprocess.run(
            [output / "probe", case], cwd=directory, env=env, timeout=12,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
        )
        log = result.stdout.decode(errors="replace")
        (directory / "probe.log").write_text(log)
        assert "CHECK main" in log, "failed to initialize OpenGL/EGL"
        data = log.split("CHECK main", 1)[1]
        assert result.returncode == 0, next(
            (line for line in data.splitlines() if "BGFX FATAL" in line),
            f"process exited {result.returncode}",
        )
        assert "CHECK finished" in data
        assert "GL_INVALID_" not in data and "GL_FRAMEBUFFER_INCOMPLETE" not in data
        main = re.search(r"^ context=(\S+)", data)[1]
        for context, fbo in re.findall(r"PROBE FBO (?:gen|bind|delete) context=(\S+) id=(\d+)", data):
            assert context == main, f"FBO {fbo} used in {context}, expected {main}"
        if case == "screenshot":
            for name, expected in (("window-shot", (48, 192, 64)), ("second-shot", (224, 64, 16))):
                pixels = (directory / f"{name}.tga").read_bytes()
                width = int.from_bytes(pixels[12:14], "little")
                height = int.from_bytes(pixels[14:16], "little")
                offset = 18 + pixels[0] + ((height // 2) * width + width // 2) * (pixels[16] // 8)
                actual = tuple(pixels[offset:offset + 3][::-1])
                assert actual == expected, f"{name} pixel {actual}, expected {expected}"
        print(f"PASS {case}")
    except (AssertionError, OSError, TypeError, subprocess.TimeoutExpired) as error:
        print(f"FAIL {case}: {error}")
        failures += 1

sys.exit(bool(failures))