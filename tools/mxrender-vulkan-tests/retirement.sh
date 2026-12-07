#!/usr/bin/env bash
set -euo pipefail
sources=$(cd -- "$(dirname -- "$0")" && pwd)
package=$(realpath -- "$1")
shift
output=$(mktemp -d "${TMPDIR:-/tmp}/vk-wsi-retirement.XXXXXX")
echo "Logs: $output"
gcc -shared -fPIC -O2 "$sources/retirement_hook.c" -o "$output/hook.so" -ldl
g++ -std=c++17 -O2 -I"$package/include" "$sources/retirement_probe.cpp" -o "$output/probe" \
    -L"$package/lib" -Wl,--start-group -lbgfx -lbimg -lbx -Wl,--end-group -ldl -pthread -lX11
modes=(fast compat oom zero surface teardown resize query query-pressure close close-compat close-replace close-reopen fence-oom)
if grep -q '^#define BGFX_HAS_WINDOW_FRAMEBUFFER_RESIZE' "$package/include/bgfx/bgfx.h"; then
    modes+=(api-resize)
fi
if (( $# )); then
    modes=("$@")
fi
for mode in "${modes[@]}"; do
    if [[ "$mode" == query || "$mode" == query-pressure ]]; then
        "$package/bin/shaderc" -f "$sources/descriptor_graphics_v.sc" -o "$output/graphics-v.bin" --type vertex \
            --varyingdef "$sources/descriptor_varying.def.sc" --platform linux --profile spirv -i "$package/include/bgfx" >"$output/graphics-v.log" 2>&1
        "$package/bin/shaderc" -f "$sources/descriptor_graphics_f.sc" -o "$output/graphics-f.bin" --type fragment \
            --varyingdef "$sources/descriptor_varying.def.sc" --platform linux --profile spirv -i "$package/include/bgfx" >"$output/graphics-f.log" 2>&1
        break
    fi
done
cd "$output"
for mode in "${modes[@]}"; do
    env_args=()
    case "$mode" in
        compat) env_args+=(RETIREMENT_DISABLE=1);;
        oom) env_args+=(RETIREMENT_OOM=1);;
        zero) env_args+=(RETIREMENT_ZERO=1);;
        surface) env_args+=(RETIREMENT_SURFACE_LOST=1);;
        teardown) env_args+=(RETIREMENT_WAIT_OOM=1);;
        resize) env_args+=(RETIREMENT_REAL_RESIZE=1);;
        api-resize) env_args+=(RETIREMENT_REAL_RESIZE=1 RETIREMENT_API_RESIZE=1);;
        query) env_args+=(RETIREMENT_QUERY=1);;
        query-pressure) env_args+=(RETIREMENT_QUERY=1 RETIREMENT_QUERY_PRESSURE=1);;
        close) env_args+=(RETIREMENT_CLOSE=1);;
        close-compat) env_args+=(RETIREMENT_CLOSE=1 RETIREMENT_DISABLE=1);;
        close-replace) env_args+=(RETIREMENT_CLOSE=1 RETIREMENT_REPLACE=1);;
        close-reopen) env_args+=(RETIREMENT_CLOSE=1 RETIREMENT_REOPEN=1);;
        fence-oom) env_args+=(RETIREMENT_FENCE_OOM=1);;
    esac
    timeout 25s xvfb-run -a env "${env_args[@]}" LD_PRELOAD="$output/hook.so" "$output/probe" >"$output/$mode.log" 2>&1
done
python3 "$sources/retirement_check.py" "$output" "${modes[@]}"
