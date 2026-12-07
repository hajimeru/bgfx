#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
output=$(realpath -m -- "$2")
frames=$3
size=$4
shift 4
build=$(mktemp -d /tmp/egl-stress.XXXXXX)
trap 'rm -rf -- "$build"' EXIT
mkdir -p "$output"
gcc -shared -fPIC -O2 "$sources/hook.c" -o "$build/hook.so" -ldl
g++ -std=c++20 -O2 -I"$package/include" "$sources/probe.cpp" -o "$build/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -lEGL -ldl -pthread
printf '%s\n' "$package" > "$output/installed-prefix.txt"
if [ "$#" = 0 ]; then set -- upload no-upload healthy close repeat command-pressure segmented segmented-dependent segmented-interrupted large-compound-shutdown; fi
export MXR_STRESS_EXPECT_BOUNDED=1
for mode; do
    if [ "$mode" = segmented-dependent ]; then
        "$package/bin/shaderc" -f "$sources/stress_vs.sc" -o "$build/stress_vs.bin" --type vertex --platform linux \
            --profile 150 -i "$package/include/bgfx" --varyingdef "$sources/stress_varying.def.sc" >"$output/shader-vs.log" 2>&1
        "$package/bin/shaderc" -f "$sources/stress_fs.sc" -o "$build/stress_fs.bin" --type fragment --platform linux \
            --profile 150 -i "$package/include/bgfx" --varyingdef "$sources/stress_varying.def.sc" >"$output/shader-fs.log" 2>&1
        break
    fi
done
failures=0
for mode; do
    status=0
    timeout 60s xvfb-run -a bash -c 'export MXR_STRESS_LOG="$1"; shift; exec "$@" 2>"$MXR_STRESS_LOG"' bash \
        "$output/$mode.log" env EGL_PLATFORM=x11 LIBGL_ALWAYS_SOFTWARE=1 LD_PRELOAD="$build/hook.so" MXR_STRESS_SHADER_DIR="$build" \
        "$build/probe" "$mode" "$frames" "$size" >"$output/$mode.csv" || status=$?
    if [ "$status" -eq 0 ] && [ "$mode" = command-pressure ]; then
        grep -Eq 'action=resource-backpressure .*commandBytes=[0-9]+ uploadBytes=0 rejected=[1-9]' "$output/$mode.log" || status=21
    fi
    if [ "$status" -eq 0 ] && [ "$mode" = segmented-interrupted ]; then
        awk '/action=resume-main-bind / { if (n && $4 != fault) exit 1; fault=$4; ++n } END { if (n != 2) exit 1 }' \
            "$output/$mode.log" || status=22
    fi
    printf '%s %s\n' "$mode" "$status" | tee "$output/$mode.exit"
    if [ "$status" -ne 0 ]; then
        tail -n 5 "$output/$mode.log"
        failures=$((failures+1))
    fi
done
test "$failures" -eq 0
