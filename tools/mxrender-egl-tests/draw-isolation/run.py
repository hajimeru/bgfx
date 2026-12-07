import argparse
import os
import re
import shlex
import subprocess
from pathlib import Path


here = Path(__file__).resolve().parent
parser = argparse.ArgumentParser(description='Qt same-view draw isolation regression')
parser.add_argument('package', type=Path)
parser.add_argument('product_build', type=Path)
parser.add_argument('output', type=Path)
parser.add_argument('--product-library', type=Path)
parser.add_argument('--observe', action='store_true', help='capture baseline without enforcing the pixel assertions')
parser.add_argument('--repeat', type=int, default=1, help='repetitions of the fault in the same window and view')
parser.add_argument('--scenario', action='append', help='only run the specified scenario (repeatable)')
args = parser.parse_args()
package, build, out = (path.resolve() for path in (args.package, args.product_build, args.output))
out.mkdir(parents=True, exist_ok=True)
library = args.product_library or build / 'lib/libMxRenderLib.so'
compiler_commands = subprocess.check_output(['ninja', '-t', 'commands'], cwd=build, text=True)
command = shlex.split(next(line for line in compiler_commands.splitlines() if re.search(r' -c \S*/core/Runtime\.cpp$', line)))
obj = out / 'probe.o'
for flag, value in (('-c', here / 'probe.cpp'), ('-o', obj), ('-MF', out / 'probe.d'), ('-MT', obj)):
    command[command.index(flag) + 1] = str(value)
command[1:1] = ['-I', str(package / 'include')]
subprocess.run(command, cwd=build, check=True)

extra = Path.home() / 'mxr-shader-merger-linux/install/occt/lib'
qt_libs = shlex.split(subprocess.check_output(['pkg-config', '--libs', 'Qt5Widgets'], text=True))
binary = out / 'probe'
subprocess.run(['g++', obj, '-o', binary, library, f'-Wl,-rpath,{library.parent}',
                f'-Wl,-rpath-link,{extra}', *qt_libs, '-ldl'], check=True)
hook = out / 'hook.so'
subprocess.run(['gcc', '-shared', '-fPIC', '-O2', here / 'hook.c', '-o', hook, '-ldl', '-lEGL'], check=True)
for stem in ('vertex', 'fragment', 'compute'):
    subprocess.run([package / 'bin/shaderc', '-f', here / f'{stem}.sc', '-o', out / f'{stem}.bin',
                    '--type', stem, '--platform', 'linux', '--profile', '430' if stem == 'compute' else '150',
                    '--varyingdef', here / 'varying.def.sc', '-i', package / 'include/bgfx'], check=True)

base_env = dict(os.environ, QT_QPA_PLATFORM='xcb', LIBGL_ALWAYS_SOFTWARE='1', EGL_PLATFORM='x11',
                MXR_BGFX_LOG_LEVEL='info', MXR_BGFX_MSAA='1', LD_LIBRARY_PATH=f'{library.parent}:{extra}',
                LD_PRELOAD=str(hook))
for setting in ('BGFX_EGL_GL_STRICT', 'BGFX_EGL_GL_PRECHECK_VIEW', 'BGFX_EGL_GL_PRECHECK_WINDOW'):
    base_env.pop(setting, None)


def run_scenario(scenario, label, repeats=1, strict=False):
    env = dict(base_env, MXR_DRAW_ISOLATION_REPEAT=str(repeats))
    if strict:
        env['BGFX_EGL_GL_STRICT'] = '1'
    log = out / f'{label}.log'
    with log.open('w') as output:
        result = subprocess.run(['xvfb-run', '-a', 'timeout', '15s', binary, scenario,
                                 out / 'vertex.bin', out / 'fragment.bin', out / 'compute.bin'], cwd=out, env=env,
                                stdout=output, stderr=subprocess.STDOUT)
    return result.returncode, log.read_text(errors='replace')


failures = []
calls = {'uniform': 'glUniform', 'texture': 'glBindTexture', 'sampler': 'glBindSampler',
         'sampler-parameter': 'glSamplerParameteri', 'texture-view': 'glTextureView',
         'compute-uniform': 'glUniform', 'vertex-storage': 'glBufferData',
         'index-storage': 'glBufferData', 'vertex-upload': 'glBufferSubData'}
buffer_scenarios = ('vertex-storage501', 'index-storage501', 'vertex-upload501')
api_scenarios = ('uniform-count', 'sampler-stage', 'sampler-type', 'sampler-mip', 'stale-texture',
                 'vertex-offset', 'compute-image-mip')
scenarios = ('control', 'missing-uniform', 'missing-sampler', 'invalid-uniform', 'stale-uniform',
             'bad-format', 'uniform500', 'uniform501', 'uniform501-same-value', 'uniform501-dependent',
             'uniform502', 'uniform502-same-value', 'uniform502-dependent',
             'texture500', 'texture502', 'sampler501', 'sampler-parameter500', 'texture-view501',
             'compute-uniform500', 'compute-uniform501') + buffer_scenarios
for scenario in args.scenario or (scenarios if args.observe else scenarios + api_scenarios):
    repeats = args.repeat if scenario in ('uniform501', 'uniform502', 'texture502', 'sampler501') else 1
    exit_code, contents = run_scenario(scenario, scenario, repeats)
    target = re.search(r'TARGET view=(\d+) window=(\d+) independent=(\d+)', contents)
    tested, _, next_frame = contents.partition('FRAME next')
    tested_pixels = re.findall(r'PIXELS (?:affected|independent) (.*)', tested)
    presents = re.findall(r'PRESENT window=(\d+)', tested)
    injected = re.findall(r'INJECT .*', tested)
    fault = re.findall(r'event=gl_fault .*|event=fatal .*', tested)
    print(f'{scenario}: exit={exit_code} presents={len(presents)} pixels={list(dict.fromkeys(tested_pixels))} '
          f'injections={len(injected)}', flush=True)
    for line in fault[:1]:
        print(line, flush=True)
    expected_middle = {'control': 'ff00ff', 'missing-uniform': 'ff0000', 'missing-sampler': 'ff00ff',
                       'vertex-upload501': 'ff00ff'}.get(scenario, '000000')
    compute = scenario.startswith('compute-')
    next_right = '00ff00' if compute else '008000'
    expected_right = 'ff00ff' if scenario.endswith('-same-value') else '000000' if scenario.endswith('-dependent') else next_right
    recovered = f'ff00ff 000000 {next_right}' if scenario == 'vertex-upload501' else f'ff0000 ff00ff {next_right}'
    heartbeat = re.search(r'HEARTBEAT events=(\d+)', contents)
    injection = re.match(r'([a-z-]+)(50[012])', scenario)
    driver_injection = injection is not None
    events = re.findall(r'event=gl_fault fault=(\d+) code=(0x[0-9a-f]+) call="([^"]+)"', tested)
    package_ref = base_env.get('MXR_BGFX_PACKAGE_REVISION')
    expected_call = calls[injection[1]] if injection else ''
    expected_code = f'0x{injection[2]}' if injection else ''
    tested_action = ('retain-buffer-content' if scenario == 'vertex-upload501'
                     else 'skip-buffer-dependent-item' if scenario in buffer_scenarios
                     else f'skip-{"dispatch" if compute else "draw"}')
    recovery_action = 'resume-buffer-update' if scenario == 'vertex-upload501' else 'resume-view-draws'
    if (exit_code != 0 or not target or presents.count(target[2]) != repeats or presents.count(target[3]) != repeats
        or tested_pixels != [f'ff0000 {expected_middle} {expected_right}', '3050f0 3050f0 3050f0'] * repeats
        or re.findall(r'PIXELS (?:affected|independent) (.*)', next_frame) != [recovered, '3050f0 3050f0 3050f0']
        or not heartbeat or int(heartbeat[1]) < repeats + 1
        or (scenario in ('invalid-uniform', 'stale-uniform', 'bad-format') + api_scenarios
            and 'event=input_validation' not in tested)
        or (driver_injection and (len(injected) != repeats or len(events) != 1 or events[0][1] != expected_code
            or not events[0][2].startswith(expected_call)
            or f'fault={events[0][0]} action={tested_action}' not in tested
            or (scenario not in buffer_scenarios[:2] and f'fault={events[0][0]} action={recovery_action}' not in next_frame)
            or (package_ref and f'package_revision="{package_ref}"' not in fault[0])))
        or (compute and (tested.count('EXECUTE dispatch') != 2 or next_frame.count('EXECUTE dispatch') != 3))):
        failures.append(scenario)

if not args.observe:
    for scenario, call in (('uniform500', 'glUniform4fv'), ('uniform501', 'glUniform4fv'),
                           ('texture502', 'glBindTexture'), ('sampler501', 'glBindSampler'),
                           ('texture-view501', 'glTextureView'), ('vertex-storage501', 'glBufferData'),
                           ('index-storage501', 'glBufferData'), ('vertex-upload501', 'glBufferSubData')):
        if args.scenario and scenario not in args.scenario:
            continue
        label = f'{scenario}-strict'
        exit_code, contents = run_scenario(scenario, label, strict=True)
        print(f'{label}: exit={exit_code}', flush=True)
        if exit_code not in (-6, 134) or not re.search(rf'{call}.*GL error 0x{scenario[-3:]}', contents):
            failures.append(label)

if failures:
    print('RED: ' + ', '.join(failures), flush=True)
    if not args.observe:
        raise SystemExit(1)
