#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0

sources=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$sources/../.." && pwd)
package=$(realpath -- "$1")
output=$(mktemp -d "${TMPDIR:-/tmp}/bgfx-egl-tests.XXXXXX")
printf 'Logs: %s\n' "$output"
shift
if [ "${1:-}" = --recovery ]; then
    shift
    set -- timer timer-control occlusion occlusion-control occlusion-reuse resize resize-control \
        resize-flip-after screenshot screenshot-control msaa last-msaa-blit fault-control fault-bind \
        fault-bind-repeat fault-draw fault-draw-strict fault-read fault-query fault-timer fault-pending \
        fault-timerpool fault-occpool fault-timeralloc fault-occalloc fault-marker fault-label \
        fault-label-pending fault-marker-strict fault-label-strict fault-timeralloc-strict fault-occalloc-strict \
        fault-pre fault-post fault-present fault-present-repeat fault-lost fault-lost-main fault-compute fault-resolve \
        fault-main fault-init fault-copy fault-rtt fault-shotbind fault-shotlost fault-download \
        fault-texture-storage fault-texture-update fault-texture-name fault-refresh fault-refresh-repeat \
        fault-msaa-storage fault-msaa-status fault-lost-readback \
        fault-lost-gl fault-lost-gl-strict fault-clear-fbo fault-draw-fbo fault-read-fbo fault-resolve-fbo \
        fault-draw-fbo-before fault-rtt-clear-fbo fault-rtt-clear-depth-fbo fault-status-fbo \
        fault-bind-flip-before fault-bind-precise fault-bind-blit fault-interval fault-interval-resize fault-viewbind \
        fault-mainrestore fault-mainrestore-before fault-mainresources fault-mainshot fault-mainrestore-strict \
        fault-sidesurface fault-sidecontext fault-sidebind fault-siderestore fault-sidesurface-strict "$@"
fi

gcc -shared -fPIC -O2 "$sources/trace.c" -o "$output/trace.so" -ldl -lEGL
gcc -shared -fPIC -O2 "$sources/fault.c" -o "$output/fault.so" -ldl -lEGL
g++ -std=c++20 -O2 -I"$package/include" -I"$root/src" "$sources/probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -lEGL -ldl -pthread
for mode in "$@"; do
    if [ "$mode" = fault-compute ]; then
        "$package/bin/shaderc" -f "$sources/empty_compute.sc" -o "$output/empty_compute.bin" \
            --type compute --platform linux --profile 430 -i "$package/include/bgfx"
        export MXR_EGL_TEST_COMPUTE_SHADER="$output/empty_compute.bin"
        break
    fi
done
xvfb-run -a env EGL_PLATFORM=x11 LIBGL_ALWAYS_SOFTWARE=1 MESA_DEBUG=context \
    python3 "$sources/check.py" "$output" "$@"
