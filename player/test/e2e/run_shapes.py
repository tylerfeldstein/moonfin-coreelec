#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""End-to-end runs of amlplay on clips shaped like real titles, in the moonfin-build container, under MAML_FAKE_HW=1.

For each clip made by make_shape_clips.sh it runs the real libmoonfin_aml (every module, the fake libamcodec,
/dev/video10, DRM card, mixer and ALSA sink of each module) through amlplay with a seek script in the
format verify.py writes (absolute and relative seeks, pause, play, audio and subtitle switches, stop). It
stamps every event line on arrival and then checks, from the events, the fake hardware record
(MAML_FAKE_HW_LOG) and the fake sysfs tree:

  playback  the video event (codec, rate, Dolby Vision profile, FEL/MEL and where that came from, HDR
            type), codec_init (stream or frame mode, dv_enable), the Dolby Vision CRTC writes, the
            output mode set at the title's rate (23.976 = frac 1, 24 = frac 0), the audio route of each
            selected track (device, HDMI source, codec enum, DTS-HD rate), HDR10+ SEI removal, position
            events (at least 4 per second), the position after each seek, a still position while paused,
            the A/V sync counters;
  restore   every sysfs file the player wrote is back at the value it found, the fake card's CRTC and
            connector properties, mode (2160p60hz, frac 0), primary plane and dv_debug FEL/MEL switches
            are back at the box's idle values, the mixer controls are back, every ALSA sink, libamcodec
            handle and /dev/video10 open was closed, and the status files read 2160p60hz SDR.

Also an HTTP run: a local server with Range support that answers 401 without the X-Emby-Token header
plays one clip to its end with a seek; the token must not appear in amlplay's output. And a SIGTERM run:
amlplay stopped by SIGTERM mid-play (verify.py's restore path) must restore everything and exit 0.

  python3 -I run_shapes.py --build /build/player --media /out/media/shapes --out /out/test/shapes \
      [--only p7,dtshd] [--settle-ms 300] [--no-http] [--native]

--native runs the binaries directly (on the box); every run still
uses MAML_FAKE_HW=1, so no device, sysfs file, mixer or ALSA card is touched.

Exit status 0 when every check of every run passes, 77 (skipped) when the clips are missing. Results: <out>/<run>/{events.jsonl,stderr.txt,
hw.jsonl,checks.json,script.txt,sysfs/} and <out>/summary.json, summary.txt.
"""
import argparse
import http.server
import json
import os
import re
import shutil
import socketserver
import subprocess
import sys
import threading
import time
from pathlib import Path

SYSROOT = os.environ.get('MOONFIN_SYSROOT', '/out/sysroot')
LOADER = f'{SYSROOT}/usr/lib/ld-linux-aarch64.so.1'

# The fake card's idle values (src/display/drm_fake.cpp seed_locked from a test player "saved" lines and
# modetest). MODE_ID counts mode sets and UPDATE is a trigger, so they are not compared.
DRM_IDLE_CRTC = {'dv_enable': 0, 'dv_ll_policy': 0, 'dv_policy': 1, 'dv_mode': 5, 'enable_hdr10plus': 1,
                 'hdr_policy': 1, 'force_output': 0, 'dv_status': 0, 'dv_video_on': 0, 'EOTF': 0, 'ACTIVE': 1}
DRM_IDLE_CONN = {'CRTC_ID': 76, 'FRAC_RATE_POLICY': 0, 'hdr_cap': 58, 'dv_cap': 46, 'hdmi_hdr_status': 6}
# The idle mixer (src/audio/mixer.cpp seed_fake_locked).
MIXER_IDLE = {'HDMITX Audio Source Select': [1], 'Audio spdif_b format': [0], 'Audio I2S to HDMITX Format': [0],
              'Audio spdif format': [0], 'spdif_b out channel status': [0], 'spdif out channel status': [0x02000100],
              'PCM Playback Volume': [255, 255], 'LPCM Playback Volume': [255, 255]}
# What verify/plans/g1.yaml "menu" reads after every stop, on the fake tree.
MENU_FILES = {'/sys/class/display/mode': '2160p60hz', '/sys/class/amhdmitx/amhdmitx0/hdmi_hdr_status': 'SDR',
              '/sys/class/amdolby_vision/dv_video_on': '0', '/sys/class/tsync/enable': '1',
              '/sys/class/video/disable_video': '1', '/sys/class/video/axis': '0 278 3839 1881'}

SURROUND71 = 'surround71:CARD=AMLAUGESOUND,DEV=0'
HDMI = 'hdmi:CARD=AMLAUGESOUND,DEV=0'
ROUTES = {  # route per bitstream
    'truehd': {'device': SURROUND71, 'source': 'Tdm_B', 'codec_enum': 7, 'rate': 192000, 'channels': 8},
    'dtshd-ma': {'device': SURROUND71, 'source': 'Tdm_B', 'codec_enum': 8, 'rate': 192000, 'channels': 8,
                 'dtshd_rate': 768000},
    'eac3': {'device': HDMI, 'source': 'Spdif_b', 'codec_enum': 4, 'rate': 192000, 'channels': 2},
    'ac3': {'device': HDMI, 'source': 'Spdif_b', 'codec_enum': 2, 'rate': 48000, 'channels': 2},
}

# The seek script of every shape, in verify.py's format (ms after the first "playing" state). The clips
# are 16 s; start 1 s in. Positions: 4 s at the first seek, then 9 s, about 10.5 s minus 5 s at the
# relative seek, a 1.5 s pause, then two audio switches (each re-seeks) and a subtitle switch.
BASE_SCRIPT = [(3000, 'seek', '9000'), (5000, 'seek', '-5000'), (6500, 'pause', ''), (8000, 'play', ''),
               (9500, 'audio', '{alt}'), (11500, 'audio', '{main}'), (12500, 'sub', '{sub}'),
               (14000, 'stop', '')]

SHAPES = {
    'p7': dict(title='Dolby Vision profile 7, TrueHD Atmos', main=1, alt=2, sub=5,
                 video=dict(dv_profile=7, fel=True, fel_source='rpu', hdr_type='dolby_vision', rate=(24000, 1001),
                            codec='hevc', bit_depth=10),
                 dec_mode='STREAM', dv_enable=1, fel_written=True, mode=('2160p24hz', 1),
                 routes=['truehd', 'ac3', 'truehd'], hdr10plus=True, hdmi_hdr='DolbyVision-Std'),
    'p7b': dict(title='Dolby Vision profile 7, more tracks', main=1, alt=2, sub=3,
                   video=dict(dv_profile=7, fel=True, fel_source='rpu', hdr_type='dolby_vision',
                              rate=(24000, 1001), codec='hevc', bit_depth=10),
                   dec_mode='STREAM', dv_enable=1, fel_written=True, mode=('2160p24hz', 1),
                   routes=['truehd', 'ac3', 'truehd'], hdr10plus=True, hdmi_hdr='DolbyVision-Std', start=2000),
    'p81': dict(title='Dolby Vision profile 8.1, 24.000', main=1, alt=1, sub=3,
                    video=dict(dv_profile=8, fel=False, hdr_type='dolby_vision', rate=(24, 1), codec='hevc',
                               bit_depth=10),
                    dec_mode='FRAME', dv_enable=1, fel_written=False, mode=('2160p24hz', 0), routes=['eac3'],
                    hdr10plus=False, hdmi_hdr='DolbyVision-Std', default_sub=2),
    'p81plus': dict(title='Dolby Vision profile 8.1 with HDR10+, DD+ Atmos', main=1, alt=1, sub=3,
                   video=dict(dv_profile=8, fel=False, hdr_type='dolby_vision', rate=(24, 1), codec='hevc',
                              bit_depth=10),
                   dec_mode='FRAME', dv_enable=1, fel_written=False, mode=('2160p24hz', 0), routes=['eac3'],
                   hdr10plus=True, hdmi_hdr='DolbyVision-Std', default_sub=2),
    'dtshd': dict(title='Dolby Vision profile 8.1, DTS-HD MA', main=1, alt=1, sub=4,
                    video=dict(dv_profile=8, fel=False, hdr_type='dolby_vision', rate=(24000, 1001), codec='hevc',
                               bit_depth=10),
                    dec_mode='FRAME', dv_enable=1, fel_written=False, mode=('2160p24hz', 1), routes=['dtshd-ma'],
                    audio_profile='DTS-HD MA', hdr10plus=True, hdmi_hdr='DolbyVision-Std'),
    'hdr10': dict(title='HDR10, TrueHD Atmos', main=1, alt=2, sub=3,
                     video=dict(dv_profile=0, fel=False, hdr_type='hdr10', rate=(24000, 1001), codec='hevc',
                                bit_depth=10, stream=0),
                     dec_mode='FRAME', dv_enable=0, fel_written=False, mode=('2160p24hz', 1),
                     routes=['truehd', 'eac3', 'truehd'], hdr10plus=False, hdmi_hdr='HDR10-GAMMA_ST2084'),
    'sdr': dict(title='SDR, DD+ 5.1', main=1, alt=1, sub=3,
                   video=dict(dv_profile=0, fel=False, hdr_type='sdr', rate=(24000, 1001), codec='hevc',
                              bit_depth=8),
                   dec_mode='FRAME', dv_enable=0, fel_written=False, mode=('2160p24hz', 1), routes=['eac3'],
                   hdr10plus=False, hdmi_hdr='SDR', default_sub=2),
    'mel': dict(title='extra: Profile 7 MEL (p7 layout, MEL RPU)', main=1, alt=2, sub=5,
                video=dict(dv_profile=7, fel=False, fel_source='rpu', hdr_type='dolby_vision', rate=(24000, 1001),
                           codec='hevc', bit_depth=10),
                dec_mode='FRAME', dv_enable=1, fel_written=False, mode=('2160p24hz', 1),
                routes=['truehd', 'ac3', 'truehd'], hdr10plus=True, hdmi_hdr='DolbyVision-Std'),
}
ORDER = ['p7', 'p7b', 'p81', 'p81plus', 'dtshd', 'hdr10', 'sdr', 'mel']
TOKEN = 'e2e-4711'


class Checks:
    def __init__(self):
        self.items = []

    def check(self, name, ok, detail=''):
        self.items.append({'check': name, 'ok': bool(ok), 'detail': detail})
        return ok

    def eq(self, name, got, want):
        return self.check(name, got == want, f'got {got!r}, want {want!r}')

    @property
    def ok(self):
        return all(i['ok'] for i in self.items)


def read_jsonl(path):
    out = []
    if not path.exists():
        return out
    for line in path.read_text(errors='replace').splitlines():
        line = line.strip()
        if line.startswith('{'):
            try:
                out.append(json.loads(line))
            except json.JSONDecodeError:
                pass
    return out


def run_amlplay(args, run_dir, url, script, extra_args=(), env_extra=None, timeout=90, sigterm_after_playing=None,
                hpd=()):
    """Runs amlplay, stamping each stdout line with the monotonic time of its arrival (seconds).
    sigterm_after_playing: send SIGTERM that many seconds after the first "playing" state (as verify.py's
    restore does when a player does not stop by itself).
    hpd: (seconds after the first "playing" state, "0" or "1") writes to the fake HDMI hot plug state, as the
    kernel does when the TV leaves the input and comes back."""
    if run_dir.exists():
        shutil.rmtree(run_dir)
    run_dir.mkdir(parents=True)
    (run_dir / 'script.txt').write_text(
        '# <ms after the first "playing" state> <command> [argument]\n' +
        ''.join(f'{t} {v} {a}'.rstrip() + '\n' for t, v, a in script))
    env = dict(os.environ)
    env.update({'MAML_FAKE_HW': '1', 'MAML_SYSFS_ROOT': str(run_dir / 'sysfs'),
                'MAML_FAKE_HW_LOG': str(run_dir / 'hw.jsonl'),
                'MAML_HDMI_SETTLE_MS': str(args.settle_ms), 'MAML_LOG': os.environ.get('MAML_LOG', 'info')})
    if env_extra:
        env.update(env_extra)
    if args.native:
        # On the box (or any aarch64 system with the box's libraries): no foreign loader.
        env['LD_LIBRARY_PATH'] = str(args.build)
        cmd = [f'{args.build}/amlplay']
    else:
        cmd = [LOADER, '--library-path', f'{SYSROOT}/usr/lib:{args.build}', f'{args.build}/amlplay']
    cmd += [url, '--seek-script', str(run_dir / 'script.txt')] + list(extra_args)
    (run_dir / 'command.txt').write_text(' '.join(cmd) + '\n')
    t0 = time.monotonic()
    events = []
    with open(run_dir / 'stderr.txt', 'w') as err:
        p = subprocess.Popen(cmd, stdout=subprocess.PIPE, stderr=err, env=env, text=True, bufsize=1)
        timer = threading.Timer(timeout, p.kill)
        timer.start()
        term = None
        for line in p.stdout:
            line = line.rstrip('\n')
            try:
                ev = json.loads(line)
            except json.JSONDecodeError:
                continue
            ev['_t'] = round(time.monotonic() - t0, 4)
            events.append(ev)
            if hpd and ev.get('type') == 'state' and ev.get('state') == 'playing':
                f = run_dir / 'sysfs/sys/class/amhdmitx/amhdmitx0/hpd_state'
                for after, value in hpd:
                    threading.Timer(after, f.write_text, [value + '\n']).start()
                hpd = ()
            if (sigterm_after_playing is not None and term is None and ev.get('type') == 'state'
                    and ev.get('state') == 'playing'):
                term = threading.Timer(sigterm_after_playing, p.terminate)
                term.start()
                events.append({'type': '_sigterm_scheduled', '_t': ev['_t'], 'after_s': sigterm_after_playing})
        rc = p.wait()
        timer.cancel()
    with open(run_dir / 'events.jsonl', 'w') as f:
        for ev in events:
            f.write(json.dumps(ev) + '\n')
    return rc, events, read_jsonl(run_dir / 'hw.jsonl'), (run_dir / 'stderr.txt').read_text(errors='replace')


def sysfs_read(run_dir, path):
    p = run_dir / 'sysfs' / path.lstrip('/')
    try:
        return p.read_text().rstrip('\n').rstrip()
    except OSError:
        return None


def check_restore(c, run_dir, hw, stopped_reason='stopped', events=None, away=False):
    # The player's sysfs writes: each path ends at the value found before the first write.
    first_old, wrote = {}, set()
    for r in hw:
        if r.get('component') == 'sysfs' and r.get('op') == 'write':
            wrote.add(r['path'])
            if r['path'] not in first_old and 'old' in r:
                first_old[r['path']] = r['old']
    bad = []
    for path in sorted(wrote):
        if path not in first_old:
            bad.append(f'{path}: no value recorded before the first write')
            continue
        final = sysfs_read(run_dir, path)
        if final != first_old[path].rstrip():
            bad.append(f'{path}: {final!r}, found {first_old[path]!r}')
    c.check('restore: every sysfs value the player wrote is back', not bad,
            f'{len(wrote)} paths written; ' + ('; '.join(bad) if bad else 'all back'))
    for path, want in MENU_FILES.items():
        c.eq(f'restore: {path}', sysfs_read(run_dir, path), want)
    inst = sysfs_read(run_dir, '/sys/class/amdolby_vision/dv_inst_status') or ''
    c.check('restore: dv_inst_status idle', 'fmt NONE' in inst and 'valid 1' not in inst, inst.replace('\n', ' | '))

    drm = [r for r in hw if r.get('component') == 'drm' and r.get('op') == 'final']
    if c.check('restore: fake DRM card final state recorded', bool(drm)):
        d = drm[-1]
        c.eq('restore: output mode', (d.get('mode'), d.get('frac')), ('2160p60hz', 0))
        # Stopped without a display: the kernel cannot clear the DV state, so dv_enable stays on for it.
        idle = dict(DRM_IDLE_CRTC, **({'dv_enable': 1, 'dv_status': 1, 'dv_video_on': 1} if away else {}))
        diff = {k: (d['crtc'].get(k), v) for k, v in idle.items() if d['crtc'].get(k) != v}
        diff.update({k: (d['connector'].get(k), v) for k, v in DRM_IDLE_CONN.items() if d['connector'].get(k) != v})
        c.check('restore: CRTC and connector properties at idle', not diff, f'(got, idle): {diff}' if diff else 'idle')
        c.eq('restore: dv_debug FEL switch', d.get('dv_debug_fel'), 'enable_fel 0')
        c.eq('restore: dv_debug MEL switch', d.get('dv_debug_mel'), 'enable_mel 0')
        c.eq('restore: primary plane (fb, crtc)', (d.get('primary_fb'), d.get('primary_crtc')), (154, 76))
    mix = [r for r in hw if r.get('component') == 'mixer' and r.get('op') == 'final']
    if mix:
        got = mix[-1].get('controls', {})
        diff = {k: (got.get(k), v) for k, v in MIXER_IDLE.items() if got.get(k) != v}
        c.check('restore: mixer controls at idle', not diff, f'(got, idle): {diff}' if diff else 'idle')
    opens = [r['id'] for r in hw if r.get('component') == 'alsa' and r.get('event') == 'open']
    closes = [r['id'] for r in hw if r.get('component') == 'alsa' and r.get('event') == 'close']
    c.check('restore: every ALSA sink closed', sorted(opens) == sorted(closes), f'opened {opens}, closed {closes}')
    inits = sum(1 for r in hw if r.get('component') == 'amcodec' and r.get('op') == 'codec_init' and 'error' not in r)
    cl = sum(1 for r in hw if r.get('component') == 'amcodec' and r.get('op') == 'codec_close')
    c.check('restore: every libamcodec handle closed', inits == cl, f'{inits} codec_init, {cl} codec_close')
    vo = sum(1 for r in hw if r.get('component') == 'v4l' and r.get('op') == 'open')
    vc = sum(1 for r in hw if r.get('component') == 'v4l' and r.get('op') == 'close')
    c.check('restore: /dev/video10 closed', vo == vc, f'{vo} open, {vc} close')
    if events is not None:
        ends = [e for e in events if e.get('type') == 'state' and e.get('state') == 'ended']
        c.check(f'ended with reason {stopped_reason}', any(e.get('reason') == stopped_reason for e in ends),
                str([e.get('reason') for e in ends]))


def last(events, typ):
    xs = [e for e in events if e.get('type') == typ]
    return xs[-1] if xs else None


def state_times(events, state):
    return [e['_t'] for e in events if e.get('type') == 'state' and e.get('state') == state]


def check_shape(name, shape, args):
    c = Checks()
    run_dir = Path(args.out) / name
    start = shape.get('start', 1000)
    fmt = {'alt': shape['alt'], 'main': shape['main'], 'sub': shape['sub']}
    script = [(t, v, a.format(**fmt)) for t, v, a in BASE_SCRIPT]
    url = str(Path(args.media) / f'shape_{name}.mkv')
    rc, ev, hw, err = run_amlplay(args, run_dir, url, script, ['--start', str(start)])
    c.eq('amlplay exit code', rc, 0)
    fatal = [e for e in ev if e.get('type') == 'error' and not e.get('recoverable', True)]
    errors = [e for e in ev if e.get('type') == 'error']
    c.check('no fatal error event', not fatal, json.dumps(fatal)[:300])
    c.check('no error event', not errors, json.dumps(errors)[:300])

    # ---- tracks and video
    tracks = next((e for e in ev if e.get('type') == 'tracks'), None)
    if c.check('tracks event', tracks is not None):
        sel = tracks.get('selected', {})
        c.eq('selected audio at open (default track)', sel.get('audio'), shape['main'])
        if 'default_sub' in shape:
            c.check('default forced subtitle listed', any(s.get('index') == shape['default_sub'] and s.get('forced')
                                                          for s in tracks.get('subtitle', [])))
        if 'audio_profile' in shape:
            a = [t for t in tracks.get('audio', []) if t.get('index') == shape['main']]
            c.eq('audio profile from the parser', a[0].get('profile') if a else None, shape['audio_profile'])
    vids = [e for e in ev if e.get('type') == 'video']
    if c.check('video event', bool(vids)):
        v = vids[-1]
        want = shape['video']
        for k in ('dv_profile', 'fel', 'fel_source', 'hdr_type', 'codec', 'bit_depth'):
            if k in want:
                c.eq(f'video.{k}', v.get(k), want[k])
        c.eq('video frame rate', (v.get('frame_rate_num'), v.get('frame_rate_den')), want['rate'])
        if 'stream' in want:
            c.eq('video stream (not the cover picture)', v.get('stream'), want['stream'])
        c.eq('video size', (v.get('width'), v.get('height')), (3840, 2160))

    # ---- decoder and Dolby Vision controls
    inits = [r for r in hw if r.get('component') == 'amcodec' and r.get('op') == 'codec_init' and 'error' not in r]
    if c.check('codec_init recorded', bool(inits)):
        c.eq('codec_init dec_mode', inits[0].get('dec_mode'), shape['dec_mode'])
        c.eq('codec_init dv_enable', inits[0].get('dv_enable'), shape['dv_enable'])
        c.eq('codec_init video_type', inits[0].get('video_type'), 'HEVC')
    crtc = [r for r in hw if r.get('component') == 'drm' and r.get('op') in ('set', 'set_string')]
    fel_on = any(r.get('name') == 'dv_debug' and r.get('value') == 'enable_fel 1' for r in crtc)
    c.eq('dv_debug enable_fel 1 written', fel_on, shape['fel_written'])
    dv_on = any(r.get('name') == 'dv_enable' and r.get('value') == 1 for r in crtc)
    c.eq('CRTC dv_enable 1 written', dv_on, shape['dv_enable'] == 1)
    modes = [(r.get('mode'), r.get('frac')) for r in hw if r.get('component') == 'drm' and r.get('op') == 'modeset']
    c.check('output mode set at the title rate', bool(modes) and modes[0] == shape['mode'], f'mode sets {modes}')
    c.check('output mode back to the menu mode last', bool(modes) and modes[-1] == ('2160p60hz', 0), f'{modes}')
    outs = [e for e in ev if e.get('type') == 'output']
    playing_outs = [o for o in outs if o.get('display_mode') == shape['mode'][0]]
    c.check('output event shows the playing mode', bool(playing_outs))
    if playing_outs:
        c.eq('output hdmi_hdr_status while playing', playing_outs[-1].get('hdmi_hdr_status'), shape['hdmi_hdr'])
    hdr10p = 'HDR10+ SEI present' in err
    c.eq('HDR10+ SEI seen (and removed: this display has no HDR10+)', hdr10p and 'removed' in err, shape['hdr10plus'])

    # ---- audio routes, in the order the tracks were opened
    routes = [r for r in hw if r.get('component') == 'audio_route']
    got = [r.get('format') for r in routes]
    c.eq('audio routes in order', got, shape['routes'])
    for i, r in enumerate(routes):
        want = ROUTES.get(r.get('format'))
        if not want:
            c.check(f'audio route {i} known', False, str(r))
            continue
        for k, v in want.items():
            if k == 'device':
                c.check(f'audio route {i} ({r.get("format")}) device', str(r.get('device', '')).startswith(v),
                        r.get('device'))
            else:
                c.eq(f'audio route {i} ({r.get("format")}) {k}', r.get(k), v)

    # ---- transport
    playing = state_times(ev, 'playing')
    pos = [(e['_t'], e.get('ms')) for e in ev if e.get('type') == 'position']
    if c.check('reached playing', bool(playing)):
        t_play = playing[0]
        steady = [t for t, _ in pos if t_play + 0.5 <= t <= t_play + 2.5]
        c.check('position events at least 4 per second while playing', len(steady) >= 8, f'{len(steady)} in 2 s')
        first = [ms for t, ms in pos if t >= t_play]
        c.check('first position near the start', bool(first) and abs(first[0] - start) <= 1100,
                f'{first[:1]} vs start {start}')
        # Each seek: the first position event 0.3 s or more after the command's "playing" again.
        abs_target = 9000
        t_seek1 = t_play + 3.0
        after = [ms for t, ms in pos if t >= t_seek1 + 0.6]
        c.check('position after the seek to 9000', bool(after) and abs(after[0] - abs_target) <= 1200,
                f'{after[:3]}')
        before_rel = [ms for t, ms in pos if t <= t_play + 5.0]
        rel_from = before_rel[-1] if before_rel else None
        after_rel = [ms for t, ms in pos if t >= t_play + 5.6]
        if rel_from is not None:
            target = max(0, rel_from - 5000)
            c.check('position after the relative seek -5000', bool(after_rel) and abs(after_rel[0] - target) <= 1200,
                    f'from {rel_from}: {after_rel[:3]} vs {target}')
        paused = [t for t in state_times(ev, 'paused') if t >= t_play + 6.4]
        if c.check('paused state after pause', bool(paused)):
            # No position events while paused (they come while playing). The position must not move: the
            # first one after the resume is the position at the pause plus the time played since.
            t_p = paused[0]
            # The pause is sent 6.5 s after the first "playing". A feed thread holding the module lock once
            # delayed it by 0.5 to 2.6 s on a loaded CPU (core/player.h PriorityMutex).
            c.check('paused within 300 ms of the command', t_p - (t_play + 6.5) <= 0.3,
                    f'{(t_p - t_play - 6.5) * 1000:.0f} ms')
            t_r = next((t for t in playing if t > t_p), None)
            before = [(t, ms) for t, ms in pos if t <= t_p]
            after_r = [(t, ms) for t, ms in pos if t_r is not None and t > t_r]
            during = [ms for t, ms in pos if t_p + 0.1 <= t <= (t_r or t_p) - 0.05]
            if before and after_r:
                at_pause = before[-1][1] + (t_p - before[-1][0]) * 1000
                expect = at_pause + (after_r[0][0] - t_r) * 1000
                c.check('position held across the pause', abs(after_r[0][1] - expect) <= 200 and
                        (not during or max(during) - min(during) <= 50),
                        f'at pause ~{at_pause:.0f}, paused {t_r - t_p:.2f} s, first after resume {after_r[0][1]} '
                        f'(expected ~{expect:.0f}), {len(during)} events while paused')
            else:
                c.check('position held across the pause', False, 'no position events around the pause')
        resumed = [ms for t, ms in pos if t_play + 8.6 <= t <= t_play + 9.4]
        c.check('position advances after resume', len(resumed) >= 2 and resumed[-1] > resumed[0], f'{resumed[:1]}..{resumed[-1:]}')
        final = [ms for t, ms in pos if t_play + 13.0 <= t <= t_play + 14.0]
        c.check('position advances after the audio switches', len(final) >= 2 and final[-1] > final[0],
                f'{final[:1]}..{final[-1:]}')
    o = outs[-1] if outs else {}
    c.check('frames released', (o.get('frames_released') or 0) > 100, f"frames_released {o.get('frames_released')}, "
            f"dropped {o.get('frames_dropped')}, late {o.get('frames_late')}, reanchors {o.get('reanchors')}")
    subs = [e for e in ev if e.get('type') in ('subtitle_text', 'subtitle_bitmap') and e.get('_t', 0) >= (playing[0] + 12.5 if playing else 0)]
    c.check(f'subtitle events after the switch to stream {shape["sub"]}', bool(subs), f'{len(subs)} events')

    check_restore(c, run_dir, hw, 'stopped', ev)
    return c, {'rc': rc, 'frames_released': o.get('frames_released'), 'frames_dropped': o.get('frames_dropped'),
               'frames_skipped': o.get('frames_skipped'),
               'frames_late': o.get('frames_late'), 'reanchors': o.get('reanchors'), 'av_drift_ms': o.get('av_drift_ms'),
               'modes': modes, 'routes': got}


# ---------------------------------------------------------------- HTTP

class RangeHandler(http.server.BaseHTTPRequestHandler):
    root = None
    log = []
    sleep_s = 0         # disks asleep: every answer waits until this long after the first request
    awake_at = None

    def log_message(self, fmt, *a):
        pass

    def do_GET(self):
        tok = self.headers.get('X-Emby-Token')
        rng = self.headers.get('Range')
        RangeHandler.log.append({'path': self.path.split('?')[0], 'range': rng, 'token_ok': tok == TOKEN,
                                 'user_agent': self.headers.get('User-Agent')})
        if RangeHandler.sleep_s:
            if RangeHandler.awake_at is None:
                RangeHandler.awake_at = time.monotonic() + RangeHandler.sleep_s
            time.sleep(max(0, RangeHandler.awake_at - time.monotonic()))
        if tok != (TOKEN):
            self.send_response(401)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        f = Path(RangeHandler.root) / self.path.split('?')[0].lstrip('/')
        if not f.is_file():
            self.send_response(404)
            self.send_header('Content-Length', '0')
            self.end_headers()
            return
        size = f.stat().st_size
        start, end = 0, size - 1
        m = re.match(r'bytes=(\d*)-(\d*)', rng or '')
        if m:
            if m.group(1):
                start = int(m.group(1))
                if m.group(2):
                    end = min(int(m.group(2)), size - 1)
            elif m.group(2):
                start = max(0, size - int(m.group(2)))
            if start >= size:
                self.send_response(416)
                self.send_header('Content-Range', f'bytes */{size}')
                self.send_header('Content-Length', '0')
                self.end_headers()
                return
            self.send_response(206)
            self.send_header('Content-Range', f'bytes {start}-{end}/{size}')
        else:
            self.send_response(200)
        self.send_header('Content-Type', 'video/x-matroska')
        self.send_header('Accept-Ranges', 'bytes')
        self.send_header('Content-Length', str(end - start + 1))
        self.end_headers()
        with open(f, 'rb') as fh:
            fh.seek(start)
            left = end - start + 1
            try:
                while left > 0:
                    chunk = fh.read(min(left, 1 << 16))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    left -= len(chunk)
            except (BrokenPipeError, ConnectionResetError):
                pass


class ThreadingServer(socketserver.ThreadingMixIn, http.server.HTTPServer):
    daemon_threads = True
    allow_reuse_address = True


def check_http(args):
    c = Checks()
    RangeHandler.root = args.media
    RangeHandler.log = []
    srv = ThreadingServer(('127.0.0.1', 0), RangeHandler)
    port = srv.server_address[1]
    th = threading.Thread(target=srv.serve_forever, daemon=True)
    th.start()
    run_dir = Path(args.out) / 'http'
    url = f'http://127.0.0.1:{port}/shape_p7.mkv?static=true'
    # Seek once, then play to the end of the clip (no stop command).
    script = [(2000, 'seek', '11000'), (4000, 'audio', '2')]
    try:
        rc, ev, hw, err = run_amlplay(args, run_dir, url, script,
                                      ['--headers', json.dumps({'X-Emby-Token': TOKEN})], timeout=90)
    finally:
        srv.shutdown()
    reqs = RangeHandler.log
    (run_dir / 'http-requests.json').write_text(json.dumps(reqs, indent=1))
    c.eq('amlplay exit code', rc, 0)
    c.check('every request carried the token header', bool(reqs) and all(r['token_ok'] for r in reqs),
            f'{len(reqs)} requests')
    c.check('range requests after open (seeks)', sum(1 for r in reqs if r['range'] and r['range'] != 'bytes=0-') >= 1,
            str([r['range'] for r in reqs][:8]))
    out_text = (run_dir / 'events.jsonl').read_text() + err
    c.check('token absent from events and logs', TOKEN not in out_text)
    c.check('reached playing', bool(state_times(ev, 'playing')))
    v = last(ev, 'video') or {}
    c.eq('video over HTTP: dv_profile, fel', (v.get('dv_profile'), v.get('fel')), (7, True))
    routes = [r.get('format') for r in hw if r.get('component') == 'audio_route']
    c.eq('audio routes over HTTP', routes, ['truehd', 'ac3'])
    errors = [e for e in ev if e.get('type') == 'error']
    c.check('no error event', not errors, json.dumps(errors)[:300])
    check_restore(c, run_dir, hw, 'eof', ev)
    return c, {'rc': rc, 'requests': len(reqs)}


def check_sleeping(args):
    """The server's disks are asleep: nothing is answered for 6 s, three times the player's network timeout (2 s
    here, 15 s by default). The title must still open and play, with no error event."""
    c = Checks()
    RangeHandler.root, RangeHandler.log = args.media, []
    RangeHandler.sleep_s, RangeHandler.awake_at = 6, None
    srv = ThreadingServer(('127.0.0.1', 0), RangeHandler)
    threading.Thread(target=srv.serve_forever, daemon=True).start()
    run_dir = Path(args.out) / 'sleeping'
    url = f'http://127.0.0.1:{srv.server_address[1]}/shape_p7.mkv?static=true'
    try:
        rc, ev, hw, err = run_amlplay(args, run_dir, url, [(2000, 'stop', '')],
                                      ['--headers', json.dumps({'X-Emby-Token': TOKEN}),
                                       '--options', json.dumps({'network_timeout_ms': 2000})], timeout=60)
    finally:
        srv.shutdown()
        RangeHandler.sleep_s, RangeHandler.awake_at = 0, None
    c.eq('amlplay exit code', rc, 0)
    playing = state_times(ev, 'playing')
    c.check('reached playing, after the disks woke', bool(playing) and playing[0] >= 6, str(playing[:1]))
    errors = [e for e in ev if e.get('type') == 'error']
    c.check('no error event', not errors, json.dumps(errors)[:300])
    check_restore(c, run_dir, hw, events=ev)
    return c, {'rc': rc, 'requests': len(RangeHandler.log)}


def check_sigterm(args):
    """SIGTERM while playing FEL: amlplay stops the player, which restores everything, and exits 0 within the
    10 s verify.py gives it."""
    c = Checks()
    run_dir = Path(args.out) / 'sigterm'
    url = str(Path(args.media) / 'shape_p7.mkv')
    t0 = time.monotonic()
    rc, ev, hw, err = run_amlplay(args, run_dir, url, [], ['--start', '3000'], sigterm_after_playing=4.0, timeout=60)
    sched = next((e['_t'] for e in ev if e.get('type') == '_sigterm_scheduled'), None)
    took = time.monotonic() - t0 - (sched or 0) - 4.0
    c.eq('amlplay exit code after SIGTERM', rc, 0)
    c.check('closed within 10 s of SIGTERM', sched is not None and took < 10, f'{took:.2f} s')
    c.check('signal noted', 'signal, stopping' in err)
    check_restore(c, run_dir, hw, 'stopped', ev)
    return c, {'rc': rc, 'close_s': round(took, 2)}


def check_hpd(args):
    """The TV leaves HDMI in the middle of a FEL title. Run 1: it comes back, and the title goes on from the
    same spot in the same mode. Run 2: the title is stopped while it is away, and everything is still put back."""
    c = Checks()
    url = str(Path(args.media) / 'shape_p7.mkv')
    run_dir = Path(args.out) / 'hpd'
    rc, ev, hw, err = run_amlplay(args, run_dir, url, [(8000, 'stop', '')], ['--start', '2000'], timeout=60,
                                  hpd=[(2.0, '0'), (4.5, '1')])
    c.eq('amlplay exit code', rc, 0)
    first = state_times(ev, 'playing')
    lost = next((e for e in ev if e.get('type') == 'state' and e.get('reason') == 'display-lost'), None)
    if c.check('held when the display leaves', lost and lost.get('state') == 'paused', str(lost)):
        c.check('held within a second', 0 < lost['_t'] - first[0] - 2.0 < 1.0, f"{lost['_t'] - first[0]:.2f} s")
        before = [e['ms'] for e in ev if e.get('type') == 'position' and e['_t'] <= lost['_t'] + 0.1]
        again = [t for t in first if t > lost['_t']]
        if c.check('plays again by itself, once', len(again) == 1, f'{again}'):
            c.check('only after the display is back and HDMI settled',
                    again[0] - first[0] >= 4.5 + args.settle_ms / 1000, f'{again[0] - first[0]:.2f} s')
            after = [e['ms'] for e in ev if e.get('type') == 'position' and e['_t'] >= again[0]]
            c.check('goes on from the same spot', bool(after) and abs(after[0] - before[-1]) < 600,
                    f'left at {before[-1]} ms, back at {after[0] if after else None} ms')
            c.check('the position moves again', bool(after) and after[-1] - after[0] > 1000,
                    f'{after[0] if after else None} to {after[-1] if after else None} ms')
    modes = [(r['mode'], r['frac'], r['result']) for r in hw if r.get('component') == 'drm' and r.get('op') == 'modeset']
    c.eq('mode sets: title, title again, menu', modes, [('2160p24hz', 1, 0), ('2160p24hz', 1, 0), ('2160p60hz', 0, 0)])
    c.check('no error event', not any(e.get('type') == 'error' for e in ev))
    check_restore(c, run_dir, hw, 'stopped', ev)
    info = {'rc': rc}

    run_dir = Path(args.out) / 'hpd-stop'
    rc, ev, hw, err = run_amlplay(args, run_dir, url, [(4000, 'stop', '')], ['--start', '2000'], timeout=60,
                                  hpd=[(2.0, '0')])
    c.eq('stopped while away: amlplay exit code', rc, 0)
    c.eq('stopped while away: playing states', len(state_times(ev, 'playing')), 1)
    check_restore(c, run_dir, hw, 'stopped', ev, away=True)
    (run_dir / 'checks.json').write_text(json.dumps(c.items, indent=1))
    return c, info


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--build', required=True)
    ap.add_argument('--media', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--only', default='')
    ap.add_argument('--settle-ms', type=int, default=300, help='MAML_HDMI_SETTLE_MS for the fake (box: 3000)')
    ap.add_argument('--no-http', action='store_true', help='skip the HTTP, SIGTERM and HDMI hot plug runs')
    ap.add_argument('--native', action='store_true',
                    help='run amlplay directly with LD_LIBRARY_PATH=--build (on the box), not through the '
                         'sysroot loader. Still MAML_FAKE_HW=1: no device is touched')
    args = ap.parse_args()
    names = [n for n in ORDER if not args.only or n in args.only.split(',')]
    missing = [n for n in names if not (Path(args.media) / f'shape_{n}.mkv').exists()]
    if missing:
        print(f'clips missing in {args.media}: {missing}; make them with make_shape_clips.sh (skipped)')
        return 77
    Path(args.out).mkdir(parents=True, exist_ok=True)
    summary, lines, all_ok = {}, [], True
    for n in names:
        c, info = check_shape(n, SHAPES[n], args)
        (Path(args.out) / n / 'checks.json').write_text(json.dumps({'title': SHAPES[n]['title'], 'info': info,
                                                                     'checks': c.items}, indent=1))
        summary[n] = {'ok': c.ok, 'passed': sum(i['ok'] for i in c.items), 'checks': len(c.items), **info}
        all_ok &= c.ok
        lines.append(f'{"PASS" if c.ok else "FAIL"} {n}: {summary[n]["passed"]}/{len(c.items)} '
                     f'({SHAPES[n]["title"]}) released {info["frames_released"]} dropped {info["frames_dropped"]} '
                     f'skipped {info["frames_skipped"]} late {info["frames_late"]} '
                     f'reanchors {info["reanchors"]}')
        for i in c.items:
            if not i['ok']:
                lines.append(f'    FAIL {i["check"]}: {i["detail"]}')
        print(lines[-1] if c.ok else '\n'.join(lines[-1 - sum(1 for i in c.items if not i['ok']):]), flush=True)
    if not args.no_http and (not args.only or 'http' in args.only.split(',')):
        c, info = check_http(args)
        (Path(args.out) / 'http' / 'checks.json').write_text(json.dumps({'info': info, 'checks': c.items}, indent=1))
        summary['http'] = {'ok': c.ok, 'passed': sum(i['ok'] for i in c.items), 'checks': len(c.items), **info}
        all_ok &= c.ok
        lines.append(f'{"PASS" if c.ok else "FAIL"} http: {summary["http"]["passed"]}/{len(c.items)}')
        for i in c.items:
            if not i['ok']:
                lines.append(f'    FAIL {i["check"]}: {i["detail"]}')
        print('\n'.join(lines[-1 - sum(1 for i in c.items if not i['ok']):]), flush=True)
    if not args.no_http and (not args.only or 'sleeping' in args.only.split(',')):
        c, info = check_sleeping(args)
        (Path(args.out) / 'sleeping' / 'checks.json').write_text(json.dumps({'info': info, 'checks': c.items}, indent=1))
        summary['sleeping'] = {'ok': c.ok, 'passed': sum(i['ok'] for i in c.items), 'checks': len(c.items), **info}
        all_ok &= c.ok
        lines.append(f'{"PASS" if c.ok else "FAIL"} sleeping: {summary["sleeping"]["passed"]}/{len(c.items)}')
        for i in c.items:
            if not i['ok']:
                lines.append(f'    FAIL {i["check"]}: {i["detail"]}')
        print('\n'.join(lines[-1 - sum(1 for i in c.items if not i['ok']):]), flush=True)
    if not args.no_http and (not args.only or 'sigterm' in args.only.split(',')):
        c, info = check_sigterm(args)
        (Path(args.out) / 'sigterm' / 'checks.json').write_text(json.dumps({'info': info, 'checks': c.items}, indent=1))
        summary['sigterm'] = {'ok': c.ok, 'passed': sum(i['ok'] for i in c.items), 'checks': len(c.items), **info}
        all_ok &= c.ok
        lines.append(f'{"PASS" if c.ok else "FAIL"} sigterm: {summary["sigterm"]["passed"]}/{len(c.items)} '
                     f'closed in {info["close_s"]} s')
        for i in c.items:
            if not i['ok']:
                lines.append(f'    FAIL {i["check"]}: {i["detail"]}')
        print('\n'.join(lines[-1 - sum(1 for i in c.items if not i['ok']):]), flush=True)
    if not args.no_http and (not args.only or 'hpd' in args.only.split(',')):
        c, info = check_hpd(args)
        (Path(args.out) / 'hpd' / 'checks.json').write_text(json.dumps({'info': info, 'checks': c.items}, indent=1))
        summary['hpd'] = {'ok': c.ok, 'passed': sum(i['ok'] for i in c.items), 'checks': len(c.items), **info}
        all_ok &= c.ok
        lines.append(f'{"PASS" if c.ok else "FAIL"} hpd: {summary["hpd"]["passed"]}/{len(c.items)}')
        for i in c.items:
            if not i['ok']:
                lines.append(f'    FAIL {i["check"]}: {i["detail"]}')
        print('\n'.join(lines[-1 - sum(1 for i in c.items if not i['ok']):]), flush=True)
    (Path(args.out) / 'summary.json').write_text(json.dumps(summary, indent=1))
    (Path(args.out) / 'summary.txt').write_text('\n'.join(lines) + '\n')
    print('ALL PASS' if all_ok else 'FAILURES', flush=True)
    return 0 if all_ok else 1


if __name__ == '__main__':
    sys.exit(main())
