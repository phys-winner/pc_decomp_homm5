"""ToE GLES A/B benchmark. Requires the private, previously verified start-save fixture.

python tools/harness/lowend_bench.py --serial SERIAL --preset min --out build/bench-min
Repeat --set NAME=VALUE to override profile variables before launch; --frames-log
temporarily enables verbose and stores per-phase [h5r] frame CPU/GPU lines.
The default fixture is build/relay-gen35/bench/saved. Never publish its saves/profiles.
Userdata is pulled, hashed, and parked intact on-device for the duration of a run.
On interruption, the finally block restores it; after power loss, recover the parked
/sdcard/HeroesV/.lowend-bench-original directory before running again.
"""
import argparse
import base64
import hashlib
import json
import math
import os
from pathlib import Path
import re
import shlex
import shutil
import struct
import statistics
import subprocess
import sys
import threading
import time
import xml.etree.ElementTree as ET

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT))
from tools.measure_pacing import parse_latency, merge_history, summarize, require_visible

PACKAGE = 'org.homm5.port'
USERDATA = '/sdcard/HeroesV/userdata'
PARKED = '/sdcard/HeroesV/.lowend-bench-original'
COMMON = dict(gfx_fsaa=0, gfx_vsync=0, gfx_shadows_quality=0, terra_quality=0,
              gfx_resolution='1280x800', skip_adventure_flyby=1, tutorial_show=0)
PRESETS = {
    'min': dict(gfx_quality=0, gfx_texture_mip=2, gfx_16bit_textures=1,
                gfx_noshadows=1, gfx_dynamic_lights=0, gfx_particles=0,
                gfx_water_reflection=0, gfx_true_water_reflection=0,
                gfx_anisotropic_filter=0, gfx_depth_tex_resolution=512),
    'max': dict(gfx_quality=1, gfx_fsaa=4, gfx_texture_mip=0, gfx_16bit_textures=0,
                gfx_noshadows=0, gfx_dynamic_lights=1, gfx_particles=1,
                gfx_water_reflection=1, gfx_true_water_reflection=1,
                gfx_anisotropic_filter=8, gfx_depth_tex_resolution=2048),
}
# ToE 3.1 bindings from the existing harness/min-runtime-vars investigation.
BINDINGS = [
    ('gfx_quality', 0xF42578, '<f'), ('gfx_noshadows', 0x10D86B0, '<B'),
    ('gfx_texture_mip', 0x10245FC, '<i'), ('gfx_vsync', 0x1002979, '<B'),
    ('gfx_particles', 0xF75CE0, '<B'), ('gfx_dynamic_lights', 0xF46331, '<B'),
    ('gfx_water_reflection', 0x103FE68, '<B'), ('gfx_true_water_reflection', 0x103FE69, '<B'),
    ('gfx_fsaa', 0x10024E8, '<i'), ('gfx_anisotropic_filter', 0xF490B0, '<i'),
    ('gfx_shadows_quality', 0x10D9E50, '<i'), ('terra_quality', 0x10008BC, '<i'),
    ('depth_resolution', 0xF7ACF8, '<i'), ('backbuffer_width', 0x1002930, '<i'),
    ('backbuffer_height', 0x1002934, '<i'),
]


def manifest(folder):
    return {p.relative_to(folder).as_posix(): hashlib.sha256(p.read_bytes()).hexdigest()
            for p in sorted(folder.rglob('*')) if p.is_file()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--serial', required=True)
    parser.add_argument('--apk', type=Path)
    parser.add_argument('--set', action='append', default=[], metavar='NAME=VALUE', dest='overrides')
    parser.add_argument('--frames-log', action='store_true', help='Enable verbose and capture per-phase frame CPU/GPU timings')
    parser.add_argument('--preset', choices=PRESETS, required=True)
    parser.add_argument('--out', type=Path, required=True)
    parser.add_argument('--fixture', type=Path, default=ROOT / 'build/relay-gen35/bench/saved')
    parser.add_argument('--look-script', type=Path, default=Path(os.environ.get('USERPROFILE', '~')) /
                        '.claude/skills/delegate/scripts/device-look.ps1')
    args = parser.parse_args()
    overrides = {}
    for item in args.overrides:
        match = re.fullmatch(r'([A-Za-z_][A-Za-z0-9_.]*)=([-+0-9.eE]+)', item)
        if not match:
            parser.error('--set requires NAME=numeric_VALUE')
        try:
            value = float(match[2])
        except ValueError:
            parser.error('--set requires NAME=numeric_VALUE')
        if not math.isfinite(value):
            parser.error('--set value must be finite')
        overrides[match[1]] = value
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=False)
    prefix = ['adb', '-s', args.serial]

    def adb(*words, binary=False, **kw):
        return subprocess.check_output(prefix + list(words), timeout=120,
                                       **({} if binary else dict(text=True, encoding='utf8')), **kw)

    def shell(*words):
        return adb('shell', ' '.join(shlex.quote(str(w)) for w in words)).strip()

    def private_write(path, data):
        subprocess.run(prefix + ['shell', 'run-as', PACKAGE, 'sh', '-c',
                       shlex.quote('cat > ' + shlex.quote(path))], input=data,
                       check=True, timeout=30)

    def tap(x, y, wait=2):
        shell('input', 'tap', x, y)
        time.sleep(wait)

    def look(name, question):
        result = subprocess.run(['pwsh', '-NoProfile', '-File', str(args.look_script),
                                 '-Serial', args.serial, '-ApiOnly', '-OutDir', str(out / name),
                                 '-Question', question], capture_output=True, text=True,
                                encoding='utf8', timeout=180)
        (out / (name + '.txt')).write_text(result.stdout + result.stderr, encoding='utf8')
        if result.returncode or not (result.stdout.strip().lower().startswith('yes') or
                                     (name.startswith('menu-return-') and result.stdout.strip() == 'MAIN_MENU')):
            raise RuntimeError('Visual scene check failed: ' + result.stdout + result.stderr)
        return result.stdout

    if adb('get-state').strip() != 'device':
        raise RuntimeError('Requested device unavailable')
    if not args.look_script.is_file():
        raise RuntimeError('device-look.ps1 required; use --look-script')
    if len(list(args.fixture.rglob('*.sav'))) != 1:
        raise RuntimeError('Fixture must contain exactly one verified start save')
    if shell('sh', '-c', f'test -e {PARKED} && echo exists || echo absent') != 'absent':
        raise RuntimeError('Parked userdata exists: recover it first')
    shell('am', 'force-stop', PACKAGE)
    adb('pull', USERDATA, str(out / 'userdata-backup'))
    original = manifest(out / 'userdata-backup')
    (out / 'userdata-before-sha256.json').write_text(json.dumps(original, indent=2), encoding='utf8')
    private = {}
    for path in ('files/launcher/choices.properties', 'shared_prefs/port_settings.xml'):
        private[path] = adb('exec-out', 'run-as', PACKAGE, 'cat', path, binary=True)
        (out / Path(path).name).write_bytes(private[path])
    parked = False
    verbose_existed = shell('sh', '-c', 'test -e /sdcard/HeroesV/verbose && echo yes || echo no') == 'yes'
    result = dict(accepted=False, preset=args.preset, source='SurfaceFlinger presentation timestamps',
                  verbose_preexisting=verbose_existed,
                  fixture_sha256=manifest(args.fixture), battle='skipped: no fixed battle fixture',
                  render_scale=1.0, requested_graphics=COMMON | PRESETS[args.preset] | overrides)
    try:
        if args.frames_log:
            shell('touch', '/sdcard/HeroesV/verbose')
        if args.apk:
            adb('install', '-r', str(args.apk.resolve()))
            result['apk_sha256'] = hashlib.sha256(args.apk.read_bytes()).hexdigest()
        shell('mv', USERDATA, PARKED)
        parked = True
        stage = out / 'fixture'
        shutil.copytree(args.fixture, stage)
        for log in stage.glob('homm5*.log'):
            log.unlink()
        for cfg in stage.rglob('user_a2.cfg'):
            content = cfg.read_text(encoding='utf8')
            for key, value in result['requested_graphics'].items():
                content, count = re.subn(r'^setvar ' + re.escape(key) + r' = .*$',
                                         f'setvar {key} = {value}', content, flags=re.M)
                if not count:
                    content += f'\nsetvar {key} = {value}\n'
            cfg.write_text(content, encoding='utf8')
        adb('push', str(stage), USERDATA)
        choices = private['files/launcher/choices.properties'] + b'\nrenderer.toe=gles\nlast=toe\n'
        private_write('files/launcher/choices.properties', choices)
        settings = ET.fromstring(private['shared_prefs/port_settings.xml'])
        for key, value in [('render_scale', '1.0'), ('ui_scale', '1.0'), ('fps_limit', '60.0')]:
            entry = next((e for e in settings if e.get('name') == key), None)
            if entry is None:
                entry = ET.SubElement(settings, 'float', name=key)
            entry.set('value', value)
        private_write('shared_prefs/port_settings.xml', ET.tostring(settings, encoding='utf8'))
        for name, command in {
            'cpu': ('cat', '/proc/cpuinfo'), 'properties': ('getprop',),
            'gpu': ('dumpsys', 'SurfaceFlinger'), 'display': ('dumpsys', 'display'),
            'package': ('dumpsys', 'package', PACKAGE), 'thermal-before': ('dumpsys', 'thermalservice'),
            'battery-before': ('dumpsys', 'battery'), 'storage': ('df', '-h', '/sdcard')}.items():
            (out / (name + '.txt')).write_text(shell(*command), encoding='utf8')
        shell('am', 'start', '-n', PACKAGE + '/.GameActivity')
        time.sleep(35)
        menu_answer = look('main-menu', 'Is the Heroes V main menu visible with Single Player? '
             'Answer yes/no first. Give Settings / Настройки button center as TARGET=(x,y). Screenshot only.')
        if any(k.startswith('port_') for k in overrides):
            def target(answer):
                match = re.search(r'TARGET\s*=\s*\(\s*(\d+)\s*,\s*(\d+)\s*\)', answer)
                if not match:
                    raise RuntimeError('Settings navigation target missing: ' + answer)
                tap(int(match[1]), int(match[2]))
            target(menu_answer)
            answer = look('settings', 'Is the Settings screen visible? Answer yes/no first. '
                          'Give Доп. графика tab center as TARGET=(x,y). Screenshot only.')
            target(answer)
            mode = int(max(0, min(3, overrides.get('port_world_filter', 2))) + 0.5)
            expected_filter = ('Билинейный', 'Бикубический', 'FSR 1', 'SGSR 1')[mode]
            answer = look('graphics-verify', 'Is Фильтр игры currently showing ' + expected_filter +
                          '? Answer yes/no first, read the selected text. '
                          'Give Эффекты section/tab center as TARGET=(x,y). Screenshot only.')
            target(answer)
            expected_fog = 'unchecked / Выкл.' if overrides.get('port_fog', 1) == 0 else 'checked / Вкл.'
            answer = look('fog-verify', 'Is the Туман (fog) setting ' + expected_fog +
                 '? Answer yes/no first and describe its checkbox. Give the button to close Settings and return to main menu (OK/Принять/Назад) as TARGET=(x,y). Screenshot only.')
            result['port_verification'] = dict(method='device-look Settings > Доп. графика',
                                             fog=overrides.get('port_fog', 1),
                                             world_filter=overrides.get('port_world_filter', 2))
            target(answer)
            time.sleep(2)
            for back_step in range(4):
                answer = look('menu-return-' + str(back_step),
                              'Is a game menu or settings screen visible? Answer yes/no first. '
                              'If the MAIN MENU with Single Player is visible, output MAIN_MENU. '
                              'Otherwise give the Назад/Back button to return toward main menu as TARGET=(x,y). Screenshot only.')
                if 'MAIN_MENU' in answer:
                    break
                target(answer)
            else:
                raise RuntimeError('Could not return from settings to main menu')
        # Verified 2340x1080 ToE Russian menu path: Single Player > Scenarios > Load.
        tap(2061, 665)
        tap(2010, 818)
        tap(2020, 814)
        look('load-menu', 'Is the Load Game screen visible with exactly one save? '
             'Answer yes/no first; identify save name. Screenshot only.')
        tap(650, 252)
        tap(645, 881, 40)
        look('map-start', 'Is the adventure map fully visible with no menu, dialogue, '
             'loading screen, town or battle? Ignore normal unexplored black fog-of-war. Answer yes/no first. Screenshot only.')
        log = shell('cat', USERDATA + '/homm5.log')
        if not re.search(r'\[h5r\] frame \d+ \(OpenGL ES\)', log):
            raise RuntimeError('Engine log does not confirm GLES')
        result['renderer_evidence'] = [line for line in log.splitlines()
                                       if re.search(r'CreateDevice|render-scale=|GL_RENDERER|GL_VERSION', line)]
        layers = shell('dumpsys', 'SurfaceFlinger', '--list').splitlines()
        candidates = [s for s in layers if 'SurfaceView[' + PACKAGE in s and '(BLAST)' in s]
        if len(candidates) != 1:
            raise RuntimeError('Expected exactly one ToE SurfaceView')
        layer = candidates[0]
        result['layer'] = layer
        result['pid'] = shell('pidof', PACKAGE)
        maps = shell('run-as', PACKAGE, 'cat', '/proc/' + result['pid'] + '/maps')
        libs = {line.split()[-1] for line in maps.splitlines() if line.endswith('/libhomm5.so')}
        result['library_sha256'] = [shell('run-as', PACKAGE, 'sha256sum', lib) for lib in libs]
        # Read effective graphics from the ToE guest's registered variables, rather than cfg alone.
        pages = {}
        effective = {}
        for name, address, fmt in BINDINGS:
            page = (0x2000000000 + address) // 4096
            if page not in pages:
                raw = shell('sh', '-c', f'run-as {PACKAGE} dd if=/proc/{result["pid"]}/mem '
                            f'bs=4096 skip={page} count=1 2>/dev/null | base64')
                pages[page] = base64.b64decode(raw)
            effective[name] = struct.unpack_from(fmt, pages[page], address % 4096)[0]
        result['effective_graphics'] = effective
        result['unverified_runtime_settings'] = ['gfx_16bit_textures (cfg only; no known guest binding)']
        if effective['depth_resolution'] != result['requested_graphics']['gfx_depth_tex_resolution']:
            raise RuntimeError('Shadow depth resolution differs from requested preset')
        if (effective['backbuffer_width'], effective['backbuffer_height']) != (2340, 1080):
            raise RuntimeError('This fixed UI path requires a 2340x1080 native backbuffer')
        if result['requested_graphics']['gfx_fsaa'] == 4 and not re.search(r'multisample type \d+ quality \d+: 4 samples', log):
            raise RuntimeError('Maximum preset did not create an actual 4x MSAA backbuffer')
        result['engine_adjusted_graphics'] = {}
        for key, value in effective.items():
            if key in result['requested_graphics'] and value != result['requested_graphics'][key]:
                # The existing final_device_check also allows either runtime value here.
                # Keep the requested max setting and explicitly record the engine's value.
                if key == 'gfx_dynamic_lights' and args.preset == 'max' and value in (0, 1):
                    result['engine_adjusted_graphics'][key] = value
                    continue
                raise RuntimeError(f'Effective {key}={value}, requested {result["requested_graphics"][key]}')
        def camera_state():
            cache = {}

            def read(address, size):
                page, offset = divmod(address, 4096)
                if offset + size > 4096:
                    return read(address, 4096 - offset) + read(address + 4096 - offset, size - 4096 + offset)
                if page not in cache:
                    raw = shell('sh', '-c', f'run-as {PACKAGE} dd if=/proc/{result["pid"]}/mem '
                                f'bs=4096 skip={(0x2000000000 + address)//4096} count=1 2>/dev/null | base64')
                    cache[page] = base64.b64decode(raw)
                return cache[page][offset:offset + size]

            def u32(address):
                return struct.unpack('<I', read(address, 4))[0]

            head = u32(0xFE719C)
            entry = u32(head + 4)
            interface = u32(entry + 8)
            base = (interface + 4 + u32(u32(interface + 4) + 4)) & 0xffffffff
            screen = (base - u32(u32(u32(base) - 4) + 4)) & 0xffffffff
            if u32(screen) != 0xE230E4:
                raise RuntimeError('ToE active screen is not the adventure map')
            camera = u32(screen + 0xA4)
            return dict(screen_vptr=hex(u32(screen)), camera_vptr=hex(u32(camera)),
                        pose=struct.unpack('<10f', read(camera + 0x70, 40)))

        result['camera_start'] = camera_state()
        reference = args.fixture.parent / 'camera-reference.json'
        if reference.is_file():
            expected = json.loads(reference.read_text(encoding='utf8'))
            if any(abs(a - b) > .0001 for a, b in zip(expected['pose'], result['camera_start']['pose'])):
                raise RuntimeError('Loaded camera differs from fixture reference')
            result['camera_reference_matched'] = True
        result['measurements'] = {}
        for mode in ('still', 'pan'):
            frame_before = shell('cat', USERDATA + '/homm5.log') if args.frames_log else ''
            require_visible(shell('dumpsys', 'window'))
            stop = threading.Event()
            errors = []
            pan_events = []

            def pan():
                try:
                    reverse = False
                    while not stop.is_set():
                        x1, x2 = (850, 1150) if reverse else (1150, 850)
                        shell('input', 'swipe', x1, 480, x2, 480, 1000)
                        pan_events.append(dict(t=time.monotonic() - start, from_x=x1, to_x=x2))
                        if len(pan_events) == 1:
                            result['camera_after_first_pan'] = camera_state()
                        reverse = not reverse
                except Exception as error:
                    errors.append(str(error))

            thread = threading.Thread(target=pan) if mode == 'pan' else None
            folder = out / mode
            folder.mkdir()
            history = []
            previous_period = None
            start = time.monotonic()
            if thread:
                thread.start()
            try:
                poll = 0
                while time.monotonic() - start < 20:
                    raw = shell('dumpsys', 'SurfaceFlinger', '--latency', layer)
                    (folder / f'{poll:04}.txt').write_text(raw, encoding='utf8')
                    period, stamps = parse_latency(raw)
                    if previous_period is not None and period != previous_period:
                        raise RuntimeError('Refresh period changed during capture')
                    previous_period = period
                    history = merge_history(history, stamps)
                    poll += 1
                    time.sleep(.25)
            finally:
                stop.set()
                if thread:
                    thread.join(timeout=125)
            if errors:
                raise RuntimeError('Pan injector failed: ' + str(errors))
            measurement = summarize(history, period)
            if args.frames_log:
                current = shell('cat', USERDATA + '/homm5.log')
                new = current[len(frame_before):] if current.startswith(frame_before) else current
                lines = [line for line in new.splitlines() if '[h5r] frame ' in line]
                (folder / 'frames.log').write_text('\n'.join(lines), encoding='utf8')
                # First interval straddles the phase boundary; discard it.
                samples = [tuple(map(float, m)) for line in lines[1:]
                           for m in re.findall(r'([\d.]+) ms cpu,.*?([\d.]+) ms GPU', line)]
                measurement['frame_timing_samples'] = len(samples)
                measurement['cpu_ms'] = statistics.median(s[0] for s in samples) if samples else None
                measurement['gpu_ms'] = statistics.median(s[1] for s in samples) if samples else None
            if measurement['duration_s'] < 18:
                raise RuntimeError('Insufficient presentation coverage')
            result['measurements'][mode] = measurement
            if mode == 'still':
                result['camera_after_still'] = camera_state()
                if result['camera_after_still']['pose'] != result['camera_start']['pose']:
                    raise RuntimeError('Camera moved during still measurement')
            if mode == 'pan':
                result['pan_events'] = pan_events
                if result['camera_after_first_pan']['pose'] == result['camera_start']['pose']:
                    raise RuntimeError('Swipe did not move the camera')
            look('map-' + mode, 'Is the adventure map visible without menu or dialog? '
                 'Answer yes/no first. Screenshot only.')
            if shell('pidof', PACKAGE) != result['pid']:
                raise RuntimeError('Game process changed')
            require_visible(shell('dumpsys', 'window'))
        adb('pull', USERDATA + '/homm5.log', str(out / 'homm5.log'))
        for name in ('thermalservice', 'battery'):
            (out / (name + '-after.txt')).write_text(shell('dumpsys', name), encoding='utf8')
        result['accepted'] = True
    except BaseException as error:
        result['error'] = str(error)
        raise
    finally:
        shell('am', 'force-stop', PACKAGE)
        if args.frames_log and not verbose_existed:
            shell('rm', '/sdcard/HeroesV/verbose')
        if parked:
            # Only the benchmark copy is removed. The original directory was never modified.
            shell('rm', '-rf', USERDATA)
            shell('mv', PARKED, USERDATA)
        for path, data in private.items():
            private_write(path, data)
        adb('pull', USERDATA, str(out / 'userdata-restored'))
        restored = manifest(out / 'userdata-restored')
        result['userdata_restored_sha256_equal'] = restored == original
        (out / 'userdata-after-sha256.json').write_text(json.dumps(restored, indent=2), encoding='utf8')
        (out / 'result.json').write_text(json.dumps(result, indent=2), encoding='utf8')
        if restored != original:
            raise RuntimeError('Userdata restoration SHA256 mismatch')
    print(json.dumps({mode: round(row['fps'], 3) for mode, row in result['measurements'].items()}))


if __name__ == '__main__':
    main()
