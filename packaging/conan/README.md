# Patched BGFX Conan package

The fork packages BGFX API 154 as `bgfx/1.154.0-mxrpatches.1@internal/mxrender`.
The [source lock](source-lock.json) pins BGFX, bimg, bx, and bgfx.cmake. The
[patches](patches) add the GLSL 150 OpenGL shader header and Vulkan vertex shader
`gl_PointSize` support.

Use Git, Python 3.12 or newer, Conan 2, and CMake. Select a Conan 2 profile for
your native Windows or Linux toolchain with C++20 or newer. From the fork root,
stage the recipe into a new directory and create a Debug package.

```sh
python packaging/conan/stage.py ../bgfx-conan-stage
conan create ../bgfx-conan-stage --user internal --channel mxrender -s build_type=Debug
```

By default the staging script fetches the four locked commits and archives their
trees, then applies both patches to the staged BGFX tree. For offline staging,
pass `--local-repos <directory>`. That directory must contain Git repositories
named `bgfx`, `bx`, `bimg`, and `bgfx.cmake` with the respective commits.
Checked-out branches and working-tree changes have no effect on staging.

To verify the recipe revision without compiling, run the following command. The
expected revision is `c11a2541abd3baaaf9e19e9ad82dcdf1`.

```sh
conan export ../bgfx-conan-stage --user internal --channel mxrender
```
