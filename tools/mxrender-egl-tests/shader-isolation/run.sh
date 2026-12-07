#!/usr/bin/env bash
set -euo pipefail
ulimit -c 0
sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
output=$(realpath -m -- "$2")
mkdir -p "$output"
printf '%s\n' "$package" > "$output/installed-prefix.txt"
g++ -std=c++20 -O2 -I"$package/include" "$sources/probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -lX11 -lEGL -ldl -pthread
failures=0
for mode in control compile link cache-miss; do
    status=0
    BGFX_EGL_GL_STRICT=0 EGL_PLATFORM=x11 LIBGL_ALWAYS_SOFTWARE=1 timeout 15s xvfb-run -a "$output/probe" "$mode" \
        >"$output/$mode.log" 2>&1 || status=$?
    echo "$mode exit=$status"
    if [[ "$status" != 0 ]]; then
        failures=$((failures+1))
    elif [[ "$mode" == compile || "$mode" == link ]]; then
        call=glGetProgramiv
        [[ "$mode" == compile ]] && call=glGetShaderiv
        fault=$(sed -nE "s/.*EGL GL fault #([0-9]+).*operation=$call.*origin=status.*/\1/p" "$output/$mode.log" | head -n1)
        if [[ -z "$fault" ]] || ! grep -q "EGL GL fault #$fault shaderStage=" "$output/$mode.log" \
            || ! grep -q "EGL GL fault #$fault action=skip-program-dependent-item" "$output/$mode.log"; then
            echo "$mode diagnostic is missing the linked status, driver detail or skipped item"
            failures=$((failures+1))
        fi
    fi
    grep -E '^(PIXELS|FATAL)' "$output/$mode.log" || true
done
for mode in compile link; do
    status=0
    BGFX_EGL_GL_STRICT=1 EGL_PLATFORM=x11 LIBGL_ALWAYS_SOFTWARE=1 timeout 15s xvfb-run -a "$output/probe" "$mode" \
        >"$output/$mode-strict.log" 2>&1 || status=$?
    echo "$mode strict exit=$status"
    if [[ "$status" != 134 ]] || ! grep -Eq '^FATAL .*glGet(Shader|Program)iv\(GL_(COMPILE|LINK)_STATUS\)' "$output/$mode-strict.log"; then
        failures=$((failures+1))
    fi
done
test "$failures" -eq 0
