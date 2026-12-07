# EGL resource queue regression

Run against an installed BGFX package on Linux with Xvfb and Mesa.

```sh
bash tools/mxrender-egl-tests/resource-queue/run.sh /absolute/bgfx/prefix /absolute/results 240 256
```

The interposer returns `EGL_BAD_ACCESS` for the main context without changing the current context or either surface. The probe covers steady uploads, an outage with and without uploads, command-only backpressure, closing a window during an outage, an outage that interrupts replay, and independent and dependent windows during replay. Each upload carries a release callback. The probe checks the outage upload ceiling, ownership and completion, actual presents and per-window screenshot pixels, the latest admitted texture data, and the screenshot and readback failure counts. It also reads an independent texture before destroying it in the same frame while other uploads remain pending.

The output contains per-frame CSV, process exit status and raw fault logs. `outstanding_bytes` measures upload data held through release callbacks. RSS includes renderer, allocator and driver memory. Keep the two measures separate when comparing packages.
