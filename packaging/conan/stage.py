import argparse
import json
import os
import shutil
import subprocess
import tarfile
import tempfile
from pathlib import Path


RECIPE = Path(__file__).resolve().parent
PATCHES = (
    "0001-Use-GLSL-150-for-OpenGL-3.2-shader-headers.patch",
    "0001-shaderc-support-gl_PointSize-in-Vulkan-vertex-shader.patch",
    "0002-Keep-OpenGL-VAOs-within-their-active-context.patch",
    "0003-Keep-EGL-window-queries-out-of-main-context-pools.patch",
    "0004-Keep-EGL-framebuffers-in-their-owning-context.patch",
    "0005-Resolve-before-trailing-EGL-blits-and-clear-clipped-query-results.patch",
    "0006-Isolate-EGL-faults-and-report-recoverable-output-failures.patch",
    "0007-Protect-EGL-transfer-query-and-framebuffer-recovery-boundaries.patch",
    "0008-Reject-failed-EGL-transfers-and-stale-render-targets.patch",
    "0009-Prefix-and-escape-BGFX-fallback-runtime-output.patch",
    "0010-Retain-context-addresses-and-mark-truncated-fallback-logs.patch",
    "0011-Contain-rendering-faults-and-retire-Vulkan-swapchains.patch",
    "0012-Recover-EGL-resource-work-and-Vulkan-window-and-buffer-failures.patch",
    "0013-Bound-EGL-resource-replay-and-protect-dependent-outputs.patch",
    "0014-Isolate-rejected-OpenGL-draw-inputs.patch",
    "0015-Contain-graphics-failures-and-recover-window-output.patch",
    "0016-Report-OpenGL-startup-through-the-active-context.patch",
)


def git(directory, *args, **kwargs):
    subprocess.run(["git", "-C", str(directory), *args], check=True, **kwargs)


def stage(output, local_repos):
    lock = json.loads((RECIPE / "source-lock.json").read_text(encoding="utf-8"))
    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".bgfx-conan-", dir=output.parent) as temp:
        scratch = Path(temp)
        staged = scratch / "recipe"
        staged.mkdir()
        for filename in ("conanfile.py", "source-lock.json"):
            shutil.copyfile(RECIPE / filename, staged / filename)

        for name, entry in lock["dependencies"].items():
            commit = entry["commit"]
            if local_repos is None:
                repository = scratch / name
                repository.mkdir()
                git(repository, "init", "--quiet", "--bare")
                git(repository, "fetch", "--no-tags", "--depth=1", entry["repository"], commit)
            else:
                repository = local_repos / name

            destination = staged / "upstream" / entry["directoryName"]
            destination.mkdir(parents=True)
            with tempfile.TemporaryFile() as archive:
                git(repository, "archive", "--format=tar", commit, stdout=archive)
                archive.seek(0)
                with tarfile.open(fileobj=archive, mode="r:") as source:
                    source.extractall(destination, filter="data")

        bgfx = staged / "upstream" / lock["dependencies"]["bgfx"]["directoryName"]
        # Keep patch application independent of a Git checkout enclosing the output.
        patch_env = {**os.environ, "GIT_CEILING_DIRECTORIES": str(bgfx.parent)}
        for patch in PATCHES:
            git(bgfx, "-c", "core.autocrlf=false", "apply", "--whitespace=nowarn",
                str(RECIPE / "patches" / patch), env=patch_env)

        # Match the bytes of this file in the validated Conan export.
        renderer = bgfx / "src" / "renderer_gl.cpp"
        renderer.write_bytes(renderer.read_bytes().replace(b"\n", b"\r\n"))

        staged.rename(output)


def main():
    parser = argparse.ArgumentParser(description="Stage the pinned BGFX Conan recipe.")
    parser.add_argument("output", type=Path, help="new directory for the staged recipe")
    parser.add_argument("--local-repos", type=Path,
                        help="directory containing local bgfx, bx, bimg, and bgfx.cmake Git repos")
    args = parser.parse_args()
    output = args.output.resolve()
    if output.exists():
        parser.error(f"output already exists: {output}")
    stage(output, args.local_repos)
    print(f"Staged BGFX Conan recipe in {output}")


if __name__ == "__main__":
    main()
