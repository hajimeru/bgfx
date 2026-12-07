#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
shift
output=$(mktemp -d "${TMPDIR:-/tmp}/vk-buffer.XXXXXX")
printf 'Logs: %s\n' "$output"
gcc -shared -fPIC -O2 "$sources/buffer_hook.c" -o "$output/hook.so" -ldl
g++ -std=c++20 -O2 -I"$package/include" "$sources/buffer_probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -ldl -pthread -lX11
for stage in vs fs; do
    type=fragment
    if [ "$stage" = vs ]; then type=vertex; fi
    "$package/bin/shaderc" -f "$sources/buffer_$stage.sc" -o "$output/buffer_$stage.bin" --type "$type" \
        --platform linux --profile spirv -i "$package/include/bgfx" --varyingdef "$sources/buffer_varying.def.sc" \
        >"$output/$stage.log" 2>&1
done
if [ "$#" = 0 ]; then
    set -- static-vertex:control static-index:control dynamic-vertex:control dynamic-index:control \
        static-vertex:create static-index:allocate static-vertex:bind static-index:staging static-vertex:map \
        dynamic-vertex:create dynamic-index:allocate dynamic-index:bind dynamic-vertex:staging dynamic-index:map \
        dedicated-dynamic-vertex:staging dedicated-dynamic-index:map unused-storage-vertex:create
fi
failures=0
for entry; do
    kind=${entry%:*}
    fault=${entry#*:}
    test_directory="$output/$kind-$fault"
    mkdir "$test_directory"
    status=0
    (cd "$test_directory" && timeout 30s xvfb-run -a env LD_PRELOAD="$output/hook.so" "$output/probe" "$kind" "$fault") \
        >"$test_directory/probe.log" 2>&1 || status=$?
    if [ "$status" = 0 ] && python3 "$sources/buffer_check.py" "$test_directory" "$kind" "$fault"; then
        printf '%s PASS\n' "$entry"
    else
        printf '%s FAIL (exit %s)\n' "$entry" "$status"
        failures=$((failures + 1))
    fi
done
test "$failures" = 0
