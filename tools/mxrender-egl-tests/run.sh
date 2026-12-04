#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0

sources=$(cd -- "$(dirname -- "$0")" && pwd)
root=$(cd -- "$sources/../.." && pwd)
package=$(realpath -- "$1")
output=$(mktemp -d /tmp/bgfx-egl-tests.XXXXXX)
printf 'Logs: %s\n' "$output"
shift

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