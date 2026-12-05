# Patched BGFX Conan package

The fork packages BGFX API 154 as `bgfx/1.154.0-mxrpatches.1@internal/mxrender`.
The [source lock](source-lock.json) pins BGFX, bimg, bx, and bgfx.cmake. The
[patches](patches) add the GLSL 150 OpenGL shader header, Vulkan vertex shader
`gl_PointSize` support, and correct EGL context ownership for VAOs and framebuffers. EGL
window views retain CPU profiling. GPU queries continue on the main context,
and window draws proceed when a GPU query is unavailable.

On Linux EGL the renderer reports recoverable OpenGL output failures, skips
affected output, and attempts to render and present the window again on the next
frame. Windows with valid independent outputs can still present. Use
`BGFX_EGL_GL_STRICT=1` for fail-fast developer and CI runs.
Set BGFX_EGL_GL_PRECHECK_VIEW or BGFX_EGL_GL_PRECHECK_WINDOW to a BGFX
view or framebuffer index for pre-call error checks and driver debug output
in matching views. Setting both selects their intersection. The EGL regression harness takes the installation
prefix to test.

```sh
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx --recovery
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx fallback-log fallback-fatal fallback-large
```

Vulkan swapchain recreation uses presentation fences when swapchain maintenance
is available. The compatibility path waits for the device before retiring a
generation when the surface must be replaced or presentation fences are unavailable.
The Linux Vulkan test harness uses Xvfb and can run with the Khronos validation layer.

```sh
tools/mxrender-vulkan-tests/run.sh /path/to/installed/bgfx
tools/mxrender-vulkan-tests/retirement.sh /path/to/installed/bgfx
tools/mxrender-vulkan-tests/descriptor.sh /path/to/installed/bgfx
tools/mxrender-vulkan-tests/buffer.sh /path/to/installed/bgfx
```

The Qt Vulkan host uses `BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE` to resize the swapchain
of an unchanged native window. Requests are validated against the window generation.
For Linux EGL, `BGFX_HAS_EGL_WINDOW_CREATION_STATUS` enables generation-tagged
window creation results. Ordinary failures binding the main context defer resource
commands to a later frame and terminate readbacks for the skipped submission.

Use Git, Python 3.12 or newer, Conan 2, and CMake. Use a Conan host profile
that matches the compiler and architecture of your MxRender build. From the
fork root, stage the recipe into a new directory.

```sh
python packaging/conan/stage.py ../bgfx-conan-stage
```

By default the staging script fetches the four locked commits and archives their
trees, then applies the patches to the staged BGFX tree. For offline staging,
pass `--local-repos <directory>`. That directory must contain Git repositories
named `bgfx`, `bx`, `bimg`, and `bgfx.cmake` with the respective commits.
Checked-out branches and working-tree changes have no effect on staging.

Create the Debug package on Windows with the MSVC Debug runtime.

```powershell
conan create ../bgfx-conan-stage --user internal --channel mxrender -s:h build_type=Debug -s:h compiler.cppstd=20 -s:h compiler.runtime_type=Debug
```

Create the Debug package on Linux with the following command.

```sh
conan create ../bgfx-conan-stage --user internal --channel mxrender -s:h build_type=Debug -s:h compiler.cppstd=20
```

To print the recipe revision for the staged source tree without compiling, run
the following command.

```sh
conan export ../bgfx-conan-stage --user internal --channel mxrender
```
