# MxRender BGFX Conan package

The fork packages BGFX API 154 as `bgfx/1.154.0-mxrpatches.1@internal/mxrender`.
The [source lock](source-lock.json) records the BGFX fork revision on the
`mxrender-pinned` branch and the pinned bimg, bx, and bgfx.cmake revisions.
The staged BGFX tree is a Git archive of that fork commit, with packaging
files and internal planning documents in docs/superpowers filtered out. It includes the
GLSL 150 header, Vulkan `gl_PointSize`, EGL context ownership fixes, and
the launcher-controlled RenderDoc settings. EGL
window views retain CPU profiling. GPU queries continue on the main context,
and window draws proceed when a GPU query is unavailable.

MxRender reads BGFX's OpenGL startup snapshot through
`bgfx::getOpenGLStartupInfo` or the separate C symbol
`bgfx_get_opengl_startup_info_v1` on EGL or WGL. The API thread can read the result after
`bgfx::init`, including a failed attempt. A successful snapshot owns copies of
the driver strings and describes the bound context. A failure includes the
stage, call and native error when available. The API 154 interface table is
unchanged. The host and package must both include this extension.

On Linux EGL the renderer reports recoverable OpenGL output failures, skips
affected output, and attempts to render and present the window again on the next
frame. Windows with valid independent outputs can still present. Use
`BGFX_EGL_GL_STRICT=1` for fail-fast developer and CI runs.
When a checked uniform upload or texture bind fails before a draw in the
expected EGL context, the renderer can skip that draw and invalidate its
cached state. Later draws with valid inputs can continue in the same view.
The runtime log correlates `action=skip-draw` and
`action=resume-view-draws` with the original fault number.
Framebuffer and texture failures can also block dependent draws, blits and
readbacks. A complete write to a recoverable 2D texture makes its contents
available again. An invalid readback reports a terminal failure through the host
instead of delivering pixels from the failed operation. Use `[MXR_BGFX]` to
find renderer records and `fault=<id>` to follow the associated actions.
Set BGFX_EGL_GL_PRECHECK_VIEW or BGFX_EGL_GL_PRECHECK_WINDOW to a BGFX
view or framebuffer index for pre-call error checks and driver debug output
in matching views. Setting both selects their intersection. The EGL regression harness takes the installation
prefix to test.

```sh
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx --recovery
tools/mxrender-egl-tests/run.sh /path/to/installed/bgfx fault-texture-storage fault-texture-update fault-refresh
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
tools/mxrender-vulkan-tests/texture/run.sh /path/to/installed/bgfx
```

The Qt Vulkan host uses `BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE` to resize the swapchain
of an unchanged native window. Requests are validated against the window generation.
Linux X11/EGL supports in-place extent updates for an unchanged, attached window
through `BGFX_HAS_X11_EGL_WINDOW_FRAMEBUFFER_RESIZE`. The renderer applies the
requested pixel extent before submitting views and processing captures.
Windows WGL supports in-place updates of an unchanged HWND through
`BGFX_HAS_WGL_WINDOW_FRAMEBUFFER_RESIZE`. Pass the positive client extent in
physical pixels. The renderer applies it to viewport clipping and screenshot
dimensions while keeping the window framebuffer generation. A window using its
client pixel extent skips a swap when the HWND has already changed size.
Windows created with an intentionally different size opt in by requesting a
resize. The comparison allows one pixel for device-pixel rounding.
For Linux EGL, `BGFX_HAS_EGL_WINDOW_CREATION_STATUS` enables generation-tagged
window creation results. Windows WGL exposes corresponding creation results through
`BGFX_HAS_WGL_WINDOW_CREATION_STATUS`. Ordinary EGL failures binding the main context defer resource
commands and preserve their order. The render thread replays up to 128 commands and
4 MiB per frame, or one larger command when it is at the head of the queue. Views
and readbacks whose resources are ready can still run.

`BGFX_HAS_RESOURCE_ADMISSION` exposes the checked copy and screenshot APIs for
MxRender. Once an EGL fault is active, new resource operations use a 512 KiB
command admission budget and a 32 MiB upload budget. The totals include earlier
admitted work, external references and nested texture data. Before a fault is
detected, the in-flight limits are 8 MiB of command admission and the full 32-bit
upload size plus header overhead in aggregate. Uploads already admitted above
the recovery budget remain queued and block new uploads until enough data has
been released. The render thread keeps the destroy and shutdown paths available.

Use Git, Python 3.12 or newer, Conan 2, and CMake. Use a Conan host profile
that matches the compiler and architecture of your MxRender build. From the
fork root, stage the recipe into a new directory.

```sh
python packaging/conan/stage.py ../bgfx-conan-stage
```

Staging exports BGFX directly from the locked fork checkout. Use
`--bgfx-repo <checkout>` when the fork is in a different directory. The
script fetches bx, bimg, and bgfx.cmake by default. Use
`--local-repos <directory>` to export those three repositories offline.
Working-tree edits and the currently checked-out branches do not affect
the archived commits.

An assembled Conan source ZIP already contains the recipe and `upstream/`
trees. Run `conan create . --no-remote` with the matching profiles and
user/channel from the extracted root. The package smoke test compiles a
Vulkan vertex shader that writes gl_PointSize and checks the resulting SPIR-V.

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
