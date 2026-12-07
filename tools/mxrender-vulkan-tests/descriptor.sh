#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0

sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
shift
output=$(mktemp -d "${TMPDIR:-/tmp}/bgfx-vulkan-descriptor.XXXXXX")
printf 'Logs: %s\n' "$output"
baseline=false
if [ "${1:-}" = --baseline ]; then
    baseline=true
    shift
fi

gcc -shared -fPIC -O2 "$sources/descriptor_hook.c" -o "$output/hook.so" -ldl
g++ -std=c++20 -O2 -I"$package/include" "$sources/descriptor_probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -ldl -pthread

shaderc="$package/bin/shaderc"
varying="$sources/descriptor_varying.def.sc"
"$shaderc" -f "$sources/descriptor_graphics_v.sc" -o "$output/graphics-v.bin" --type vertex \
    --varyingdef "$varying" --platform linux --profile spirv -i "$package/include/bgfx" > "$output/graphics-v.log" 2>&1
"$shaderc" -f "$sources/descriptor_graphics_f.sc" -o "$output/graphics-f.bin" --type fragment \
    --varyingdef "$varying" --platform linux --profile spirv -i "$package/include/bgfx" > "$output/graphics-f.log" 2>&1
"$shaderc" -f "$sources/../mxrender-egl-tests/empty_compute.sc" -o "$output/compute.bin" \
    --type compute --platform linux --profile spirv -i "$package/include/bgfx" > "$output/compute.log" 2>&1

if [ "$#" = 0 ]; then
    set -- graphics-control graphics-pool graphics-fragmented graphics-create graphics-retry graphics-other graphics-limit graphics-reuse graphics-reset \
        compute-control compute-other text-control text-other \
        graphics-shader graphics-layout graphics-pipeline graphics-cache compute-pipeline
fi
cd "$output"
failures=0
for test; do
    status=0
    timeout 20s xvfb-run -a env LD_PRELOAD="$output/hook.so" "$output/probe" "${test%-*}" "${test##*-}" >"$test.log" 2>&1 || status=$?
    if "$baseline"; then
        printf '%s exit=%s\n' "$test" "$status"
    elif [ "$status" = 0 ] && python3 "$sources/descriptor_check.py" "$test" "$test.log"; then
        printf '%s PASS\n' "$test"
    else
        printf '%s FAIL (exit %s)\n' "$test" "$status"
        sed -n '/DESC_TEST /p' "$test.log"
        failures=$((failures + 1))
    fi
done
test "$failures" = 0
