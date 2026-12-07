#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0

sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
shift
output=$(mktemp -d "${TMPDIR:-/tmp}/bgfx-vulkan-texture.XXXXXX")
printf 'Logs: %s\n' "$output"

gcc -shared -fPIC -O2 "$sources/hook.c" -o "$output/hook.so" -ldl
g++ -std=c++20 -O2 -I"$package/include" "$sources/probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -ldl -pthread

for type in vertex fragment; do
    source="$sources/fragment.sc"
    if [ "$type" = vertex ]; then
        source="$sources/../descriptor_graphics_v.sc"
    fi
    "$package/bin/shaderc" -f "$source" -o "$output/$type.bin" --type "$type" \
        --varyingdef "$sources/../descriptor_varying.def.sc" --platform linux --profile spirv \
        -i "$package/include/bgfx" > "$output/$type.log" 2>&1
done

if [ "$#" = 0 ]; then
    set -- control create allocate
fi
failures=0
for mode; do
    cd "$output"
    mkdir "$mode"
    ln -s ../vertex.bin ../fragment.bin "$mode"
    cd "$mode"
    status=0
    TMPDIR=/tmp timeout 20s xvfb-run -a env LD_PRELOAD="$output/hook.so" "$output/probe" "$mode" >probe.log 2>&1 || status=$?
    if [ "$status" = 0 ] && python3 "$sources/check.py" "$mode"; then
        printf '%s PASS\n' "$mode"
    else
        printf '%s FAIL (exit %s)\n' "$mode" "$status"
        sed -n '/TEXTURE_TEST /p' probe.log
        failures=$((failures + 1))
    fi
done
test "$failures" = 0
