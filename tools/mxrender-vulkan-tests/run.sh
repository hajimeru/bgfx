#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0

sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
shift
output=$(mktemp -d "${TMPDIR:-/tmp}/bgfx-vulkan-tests.XXXXXX")
printf 'Logs: %s\n' "$output"
baseline=false
if [ "${1:-}" = --baseline ]; then
    baseline=true
    shift
fi

gcc -shared -fPIC -O2 "$sources/fault.c" -o "$output/fault.so" -ldl
g++ -std=c++20 -O2 -I"$package/include" "$sources/probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -ldl -pthread
if [ "$#" = 0 ]; then
    set -- control submit submit-repeat end lost semaphore-first semaphore-second attachment framebuffer \
        shot-ok shot-unreadable shot-buffer shot-map shot-duplicate
fi
failures=0
for mode; do
    status=0
    timeout 20s xvfb-run -a env LD_PRELOAD="$output/fault.so" "$output/probe" "$mode" >"$output/$mode.log" 2>&1 || status=$?
    if "$baseline"; then
        printf '%s exit=%s\n' "$mode" "$status"
    elif [ "$status" = 0 ] && python3 "$sources/check.py" "$mode" "$output/$mode.log"; then
        printf '%s PASS\n' "$mode"
    else
        printf '%s FAIL (exit %s)\n' "$mode" "$status"
        sed -n '/VK_TEST /p' "$output/$mode.log"
        failures=$((failures + 1))
    fi
done
test "$failures" = 0
