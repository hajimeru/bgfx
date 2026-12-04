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
xvfb-run -a env EGL_PLATFORM=x11 LIBGL_ALWAYS_SOFTWARE=1 MESA_DEBUG=context \
    python3 "$sources/check.py" "$output" "$@"