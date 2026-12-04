"""Deep test: plays every supported build of Prinny 1 and 2 through the same scripted routes and
compares the result with the last accepted run. Standard library only. Needs your own dumps; nothing
it makes may be committed (it all lands in recompiled/deep-test, which git ignores).

    python program/scripts/deep_test.py                     run everything, compare with the baseline
    python program/scripts/deep_test.py --accept            also make this run the new baseline
    python program/scripts/deep_test.py --only prinny1-west-1.0.3 --scenarios stage1

For each supported build found in the games folder it:
  1. copies the built programs (builds/ by default) to <out>/bin, so a running builds\\penguin-cli.exe
     is never locked, installs the game into <out>/data/<game id> ("--cli install", once) and
     recompiles it ("--cli recompile", whenever the programs changed, without hints, so the Code
     share measures the analysis alone); the first time, a warm-up run fills the glslc cache, so every
     scenario sees the same (warm) cache;
  2. runs each scenario in a hidden window ("--cli run" with PEN_HIDDEN, real controllers ignored,
     nothing played aloud) in deterministic mode (PEN_DETERMINISTIC: one guest thread at a time on a
     virtual clock, the scripted buttons written as the game presents each frame, PEN_INPUT_FILE),
     with fixed settings and fresh saves (or a checkpoint's: the game's own save, left by an earlier
     scenario, see "Checkpoints" below), and stops at a fixed frame (PEN_EXIT_FRAME); screenshots
     every few seconds, the sound output and the log;
  3. checks health (the run reached its last frame, every screenshot there, the last picture not blank,
     sound not silent, no warning or error in the log) and compares every screenshot and the sound
     bit for bit with the baseline: a deterministic run repeats exactly, so any change shows up.

<out>/report.html shows the summary and, for each changed screenshot, baseline / now / the changed pixels.
Exit code: 0 all healthy (changes are listed for review), 1 a health check failed, 2 setup problem.
"""
import argparse
import concurrent.futures
import hashlib
import html
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import time
import zlib

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
EXE = '.exe' if os.name == 'nt' else ''
ORDER = ['prinny1-west-1.0.3', 'prinny1-west-1.0.2', 'prinny1-west-1.0.0',
         'prinny2-west-1.0.3', 'prinny2-west-1.0.2', 'prinny2-west-1.0.0']

# ---- controller input (hos/hid_input.h) -------------------------------------------------------------
A, B, X, Y = 0x1, 0x2, 0x4, 0x8
LEFT, UP, RIGHT, DOWN = 0x1000, 0x2000, 0x4000, 0x8000
STICK_UP = 0x20000   # pushes the left stick all the way up

# ---- cheats: guest memory held each frame (PEN_POKE_FILE) ----------------------------------------------
# Prinny's player object, per build: the jump counter (0 on the ground, 1 after a jump, 2 after the
# double jump; held at 0, every jump is a first one) and the hit points (held at the start value, so
# hits never kill him; the HUD's hearts still go down). The guard is the two floats after the hit
# points (0.65, 0.95): the pokes only write while the object is there. Found with frame-stepping dumps
# through a jump (2026-12-02); x, y floats sit at counter - 0x7C (Prinny 1) / - 0x80 (Prinny 2).
CHEATS = {   # build: (jump counter, hit points, start value, x/y position)
    'prinny1-west-1.0.3': (0x00F7ACB8, 0x00F7ACD0, 4, 0x00F7AC3C),
    'prinny1-west-1.0.2': (0x00F7ACB8, 0x00F7ACD0, 4, 0x00F7AC3C),   # 1.0.3's (2026-12-04)
    'prinny1-west-1.0.0': (0x00F78CB8, 0x00F78CD0, 4, 0x00F78C3C),
    'prinny2-west-1.0.3': (0x01016B7C, 0x01016BA0, 3, 0x01016AFC),
    'prinny2-west-1.0.2': (0x01015B7C, 0x01015BA0, 3, 0x01015AFC),   # 0x1000 below 1.0.3's
    'prinny2-west-1.0.0': (0x01005B3C, 0x01005B60, 3, 0x01005ABC),
}


# The stage clock, per build: a global in the main module's data counting the frames left down to 0,
# with the stage's limit after it (28,800 = 8:00 in every stage seen). Held at the limit, time never
# runs out; the guard is the limit itself, so it writes only while a stage clock is there. Found from
# two dumps 60 frames apart in stage 1 and checked in stage 2 (2026-12-04).
TIMERS = {
    'prinny1-west-1.0.3': 0x04EC4090,
    'prinny1-west-1.0.2': 0x04EC4090,
    'prinny1-west-1.0.0': 0x04EC2090,
    'prinny2-west-1.0.3': 0x04F6586C,
    'prinny2-west-1.0.2': 0x04F6486C,
    'prinny2-west-1.0.0': 0x04F54844,
}


def cheat_pokes(ver, first, last=10 ** 7):
    """Infinite jumps, hit points and time."""
    jump, hp, start, _ = CHEATS[ver]
    guard = '%08X=6666263F3333733F' % (hp + 4)
    # one byte: the game keeps other state in the bytes after the counter (a ledge hang, the respawn)
    out = ['%d-%d:%08X=00?%s' % (first, last, jump, guard),
           '%d-%d:%08X=%02X000000?%s' % (first, last, hp, start, guard)]
    # one line per whole-minute limit from 3 to 15 minutes: whatever a stage's limit, its line holds it
    for minutes in range(3, 16):
        lim = struct.pack('<I', minutes * 3600).hex().upper()
        out.append('%d-%d:%08X=%s?%08X=%s' % (first, last, TIMERS[ver], lim, TIMERS[ver] + 4, lim))
    return out


def teleport(ver, frame, x, y):
    return '%d-%d:%08X=%s' % (frame, frame, CHEATS[ver][3], struct.pack('<ff', x, y).hex().upper())


def presses(frames, mask, length=6):
    return [(f, f + length - 1, mask) for f in frames]


def play_pattern(first, last):
    """Run right, jump, slash (Y), run back, hip pound (Down + B in the air): a fixed 240-frame cycle."""
    cycle = [(0, 89, RIGHT), (20, 30, B), (60, 70, B), (100, 104, Y), (110, 114, Y), (130, 160, LEFT),
             (170, 180, B), (185, 195, DOWN | B), (210, 214, Y)]
    out = []
    for base in range(first, last, 240):
        out += [(base + a, base + b, m) for a, b, m in cycle if base + b < last]
    return out


def to_stage1():
    """Both games: the title menu is up by frame 1500; A every 2 s takes New Game, the default
    difficulty and the story into stage 1 (Prinny 1 at about frame 3300, Prinny 2 about 3450)."""
    return presses(range(1500, 3400, 120), A)


def input_text(events):
    return '\n'.join('%d-%d:%X' % e for e in sorted(events)) + '\n'


def gate_route(ver):
    """Prinny 1, with the cheats: into stage 1, then dropped at the Atonement Gate near the end (the
    camera arriving there spawns the area's objects), onto the revival statue beside it (a hip pound
    takes it: the checkpoint, and what lets the gate open), onto the gate again (a hip pound opens it);
    Up enters it: the boss arena, Damien."""
    gate, statue = (2412.0, 290.0), (2386.0, 250.0)
    events = (to_stage1() + presses([3704, 3904, 4004], DOWN | B, 4) + presses([4070], UP | STICK_UP, 10))
    pokes = cheat_pokes(ver, 3600) + [teleport(ver, 3701, *gate), teleport(ver, 3901, *statue),
                                      teleport(ver, 4001, *gate)]
    return events, pokes


STAGE2_LAST = 16800


def stage2_route(ver):
    """Into each game's second stage, with the cheats: a route recorded frame by frame in a live
    session (routes/<game>_stage2.json: button events [first, last, mask] and pokes [frame, 'pos' or
    address, bytes] by presented frame), replayed exactly because runs are deterministic.
    Prinny 1: the gate route, Damien (stunned by hip pounds from above, slashed on the ground),
    the story (X skips the stills, Y the lines), the village, the Stages door (walking into it
    opens the list), Nethergrasslands (about frame 15,100). Prinny 2: the tutorial castle's statue
    and gate, the Suspicious Demon (its hit points set to 1, then slashed), the story, the Prinny
    Base, the cannon (Up, then A twice), Nethervalley (about frame 12,500). Then the play cycle."""
    game = ver.split('-')[0]
    r = json.load(open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'routes', game + '_stage2.json')))
    if game == 'prinny1':
        events, pokes = gate_route(ver)
    else:
        events, pokes = to_stage1(), cheat_pokes(ver, 3600)
    events = events + [tuple(e) for e in r['events']] + play_pattern(r['arrive'] + 120, STAGE2_LAST)
    pos = CHEATS[ver][3]
    # other addresses were found in 1.0.3; another build's game objects sit as far from 1.0.3's
    # as its player object does
    shift = pos - CHEATS[game + '-west-1.0.3'][3]
    pokes = pokes + ['%d-%d:%08X=%s' % (f, f, pos if a == 'pos' else int(a, 16) + shift, h) for f, a, h in r['pokes']]
    return events, pokes


def route_file(name):
    path = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'routes', name + '.json')
    return json.load(open(path)) if os.path.isfile(path) else None


def route_pokes(ver, r):
    """A recorded route's pokes for this build: 'pos' is the player object; other addresses were found in
    1.0.3, and another build's game objects sit as far from 1.0.3's as its player object does."""
    game = ver.split('-')[0]
    pos = CHEATS[ver][3]
    shift = pos - CHEATS[game + '-west-1.0.3'][3]
    return ['%d-%d:%08X=%s' % (f, f, pos if a == 'pos' else int(a, 16) + shift, h) for f, a, h in r['pokes']]


def save1_route(ver):
    """Prinny 1: the stage2 route as far as the village (frame 13,740), then the Save Manager: his orb
    (x about 205), Y revives him and runs his lines, A says yes to saving; the save page takes entry 0.
    Leaves the first checkpoint (routes/prinny1_save1.json)."""
    r = route_file('prinny1_save1')
    events, pokes = stage2_route(ver)
    events = [e for e in events if e[0] < r['start']] + [tuple(e) for e in r['events']]
    pokes = [p for p in pokes if int(p.split('-')[0]) < r['start']] + route_pokes(ver, r)
    return events, pokes


def clear_route(k):
    """Prinny 1, from the checkpoint after list stage k - 1: Continue (A on the title; the page takes the
    save), the stage list (walk right into the Stages door, Down k - 1 times, A), the stage's Atonement Gate
    (found in memory, the bot drops Prinny on the revival statue and the gate), its boss (HP set to 0, then
    hit), the Stage Result (A), the scenes (X, Y) to the village, and a save at the Save Manager (from his
    left, Y, then A). Recorded by the bot with the cheats from frame 1 (routes/prinny1_clear<k>.json)."""
    def build(ver):
        r = route_file('prinny1_clear%d' % k)
        return [tuple(e) for e in r['events']], cheat_pokes(ver, 1) + route_pokes(ver, r)
    return build


P1_BUILDS = ['prinny1-west-1.0.3', 'prinny1-west-1.0.2', 'prinny1-west-1.0.0']
P1_CLEARS = range(1, 7)   # list stages 1-6 (Nethergrasslands to Moab Fortress), each an hour after the one before


# ---- scenarios ------------------------------------------------------------------------------------------
# name: (last frame, screenshot every, first screenshot, input builder (build id -> button events, or
# (events, memory pokes)), versions or None[, checkpoint it starts from, checkpoint it leaves])
#
# Checkpoints are the game's own saves (the user, 2026-12-04: take a test back from where an earlier one
# ended). A scenario that leaves one ends after saving at the Save Manager; when it ran healthy, its save
# folder is kept as <out>/checkpoints/<build>/<name> (made once, replaced only with --accept, so the
# scenarios after it start from the same game). A scenario that starts from one gets that folder as its
# saves and loads it with Continue. In both, PEN_WEB_PICK=0 answers the game's save page: the first entry
# (Continue: the save; saving: the slot it was loaded from, or New Save). Each scenario is then short and
# stands alone; a missing checkpoint skips the scenario with a note.
def scenarios():
    out = {
        # the logos, the opening and the title screen, no input
        'intro': (2400, 150, 150, lambda v: [], None),
        # New Game into stage 1, then about 90 s of scripted play
        'stage1': (9000, 300, 1500, lambda v: to_stage1() + play_pattern(3600, 9000), None),
        # the end of stage 1 and the boss arena, by the cheats (Prinny 1)
        'gate': (5100, 150, 3750, gate_route, ['prinny1-west-1.0.3', 'prinny1-west-1.0.2', 'prinny1-west-1.0.0']),
        # the first boss, the story, the hub and the second stage, by a recorded route
        'stage2': (STAGE2_LAST, 600, 4200, stage2_route, list(CHEATS)),   # builds whose addresses are known
    }
    # Prinny 1's list stages, each standing alone on the checkpoint the one before it left
    r = route_file('prinny1_save1')
    if r:
        out['save1'] = (r['end'], 600, 1200, save1_route, P1_BUILDS, None, 'save1')
    for k in P1_CLEARS:
        r = route_file('prinny1_clear%d' % k)
        if r:
            out['clear%d' % k] = (r['end'], 600, 1200, clear_route(k), P1_BUILDS,
                                  'save1' if k == 1 else 'clear%d' % (k - 1), 'clear%d' % k)
    return out


WARMUP_FRAMES = 4200   # into stage 1: every shader up to there compiled once


# ---- pictures: the game's BMPs (24-bit, bottom-up) to half-size PNGs ------------------------------------
def bmp_read(path):
    d = open(path, 'rb').read()
    off = struct.unpack('<I', d[10:14])[0]
    w, h = struct.unpack('<ii', d[18:26])
    bpp = struct.unpack('<H', d[28:30])[0] // 8
    st = (w * bpp + 3) & ~3
    rows = [d[off + y * st:off + y * st + w * bpp] for y in range(abs(h))]
    if h > 0:
        rows.reverse()
    return w, abs(h), bpp, rows, hashlib.sha1(d[off:]).hexdigest()


def half_rgb(row, bpp):
    """Every other pixel of a BGR(A) row, as RGB."""
    out = bytearray(len(row) // bpp // 2 * 3)
    step = 2 * bpp
    n = len(out) // 3
    out[0::3] = row[2::step][:n]
    out[1::3] = row[1::step][:n]
    out[2::3] = row[0::step][:n]
    return bytes(out)


def png_write(path, w, h, rows):
    def chunk(t, c):
        return struct.pack('>I', len(c)) + t + c + struct.pack('>I', zlib.crc32(t + c) & 0xFFFFFFFF)
    data = b''.join(b'\0' + r for r in rows)
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', w, h, 8, 2, 0, 0, 0)) +
                chunk(b'IDAT', zlib.compress(data, 6)) + chunk(b'IEND', b''))


def png_read(path):
    """Only what png_write makes: 8-bit RGB, filter 0."""
    d = open(path, 'rb').read()
    i, idat, w, h = 8, b'', 0, 0
    while i < len(d):
        n = struct.unpack('>I', d[i:i + 4])[0]
        t, c = d[i + 4:i + 8], d[i + 8:i + 8 + n]
        if t == b'IHDR':
            w, h = struct.unpack('>II', c[:8])
        elif t == b'IDAT':
            idat += c
        i += 12 + n
    raw = zlib.decompress(idat)
    st = w * 3 + 1
    return w, h, [raw[y * st + 1:(y + 1) * st] for y in range(h)]


def shrink(bmp, png):
    """Writes the half-size PNG; returns (sha1 of the full picture, colours in a sample)."""
    w, h, bpp, rows, sha = bmp_read(bmp)
    half = [half_rgb(r, bpp) for r in rows[::2]]
    png_write(png, len(half[0]) // 3, len(half), half)
    colours = len({r[x:x + 3] for r in half[::8] for x in range(0, len(r), 24)})
    return sha, colours


def diff_image(a, b, out):
    """Changed pixels in red over a dimmed copy of the new picture; returns the count (half size)."""
    wa, ha, ra = png_read(a)
    wb, hb, rb = png_read(b)
    if (wa, ha) != (wb, hb):
        return -1
    rows, n = [], 0
    for y in range(hb):
        if ra[y] == rb[y]:
            rows.append(bytes(v // 3 for v in rb[y]))
            continue
        r = bytearray(rb[y])
        for x in range(0, wb * 3, 3):
            if ra[y][x:x + 3] != rb[y][x:x + 3]:
                r[x:x + 3] = b'\xff\x00\x00'
                n += 1
            else:
                r[x:x + 3] = bytes(v // 3 for v in r[x:x + 3])
        rows.append(bytes(r))
    png_write(out, wb, hb, rows)
    return n


# ---- running --------------------------------------------------------------------------------------------
def run(cmd, env=None, timeout=1800):
    e = {k: v for k, v in os.environ.items() if not k.startswith('PEN_') and k != 'RECOMPLAUNCHER_DATA'}
    e.update(env or {})   # only what the scenario sets
    p = subprocess.run(cmd, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=timeout)
    return p.returncode, p.stdout.decode('utf-8', 'replace')


def find_games(cli, games, out):
    rc, txt = run([cli, '--data', os.path.join(out, 'data', 'scan'), '--cli', 'scan', '--games', games], timeout=900)
    found = []
    for m in re.finditer(r'^  (\S+)\s+.*\n(?:      .*\n)*?      status: supported', txt, re.M):
        if m.group(1) not in found:
            found.append(m.group(1))
    return found


def file_sha1(*paths):
    h = hashlib.sha1()
    for p in paths:
        if os.path.isfile(p):
            h.update(open(p, 'rb').read())
    return h.hexdigest()


# The settings every run uses, whatever the user's own are: the launcher's defaults, docked, English.
SETTINGS = '''# deep test: fixed settings
video_fullscreen=0
video_vsync=1
video_smooth=1
video_scale=1
video_frame_rate=0
audio_volume=100
game_language=1
game_docked=1
player_name=Player
recomp_native=1
'''


# Picture settings vary from run to run (the user, 2026-12-04: every run adds confidence in another
# combination). Each scenario of each version gets its own, from a hash of the version, the scenario and the
# seed (--settings-seed), so a run repeats exactly and its screenshots compare with a baseline made with the
# same seed. A second combination takes over halfway, so every run also changes the picture in play.
# Applied with PEN_DEBUG_SET; only game frames are captured, so the frame rate (in-between frames, whose
# number varies with the machine) never changes a screenshot.
VIDEO_CHOICES = (('aspect', (0, 1, 2), ('16:9', '21:9', '32:9')), ('scale', (1, 2), ('Original', 'High')),
                 ('fps', (0, 120, 240, 360), ('original fps', '120 fps', '240 fps', '360 fps')),
                 ('sprites', (0, 1), ('original sprites', 'sharp sprites')), ('fonts', (1, 0), ('improved fonts', 'original fonts')))


def video_plan(ver, name, last, seed):
    """(PEN_DEBUG_SET value, readable description) for this run."""
    h = hashlib.sha1(('%s/%s/%d' % (ver, name, seed)).encode()).digest()
    sets, text, k = [], [], 0
    for frame in (1, max(2, last // 2)):
        parts, words = [], []
        for key, values, names in VIDEO_CHOICES:
            i = h[k] % len(values)
            k += 1
            parts.append('%d:%s=%d' % (frame, key, values[i]))
            words.append(names[i])
        sets += parts
        text.append('from frame %d: %s' % (frame, ', '.join(words)))
    return ','.join(sets), '; '.join(text)


def install_dir(data):
    gen = os.path.join(data, 'generated')
    for dirpath, _, names in os.walk(gen) if os.path.isdir(gen) else []:
        if 'install.ini' in names:
            return dirpath
    return None


def prepare(ver, cli, args, out, res):
    """Install, recompile when the programs changed, warm the shader cache. Returns False on failure."""
    data = os.path.join(out, 'data', ver)
    os.makedirs(data, exist_ok=True)
    open(os.path.join(data, 'penguin.ini'), 'w').write(SETTINGS)
    notes = []
    t0 = time.time()
    if not install_dir(data):
        rc, txt = run([cli, '--data', data, '--cli', 'install', ver, '--games', args.games], timeout=1800)
        if rc != 0 or not install_dir(data):
            res['build_failed'] = 'install: ' + txt[-2000:]
            return False
        notes.append('installed')
    idir = install_dir(data)
    stamp_path = os.path.join(data, 'deep-test-build.txt')
    stamp = file_sha1(cli, os.path.join(os.path.dirname(cli), 'penguin-tcc' + EXE))
    old = open(stamp_path).read().strip() if os.path.isfile(stamp_path) else ''
    if old != stamp:
        if os.path.isfile(stamp_path):
            os.remove(stamp_path)   # written last: a half-done recompile is never taken for a finished one
        hints = os.path.join(idir, 'recomp', 'hints.txt')
        if os.path.isfile(hints):
            os.remove(hints)
        rc, txt = run([cli, '--data', data, '--cli', 'recompile', ver], timeout=1800)
        if rc != 0:
            res['build_failed'] = 'recompile: ' + txt[-2000:]
            return False
        open(stamp_path, 'w').write(stamp + '\n')
        notes.append('recompiled')
    warm = os.path.join(data, 'deep-test-warm.txt')
    if not os.path.isfile(warm):
        tmp = os.path.join(out, 'runs', ver, '_warmup')
        shutil.rmtree(tmp, ignore_errors=True)
        os.makedirs(tmp)
        open(os.path.join(tmp, 'input.txt'), 'w').write(input_text(to_stage1()))
        rc, txt = run([cli, '--data', data, '--cli', 'run', ver],
                      {'PEN_DETERMINISTIC': '1', 'PEN_HIDDEN': '1', 'PEN_EXIT_FRAME': str(WARMUP_FRAMES), 'PEN_INPUT_FILE': os.path.join(tmp, 'input.txt')})
        if rc != 0:
            res['build_failed'] = 'warm-up run: ' + txt[-2000:]
            return False
        shutil.rmtree(tmp, ignore_errors=True)
        open(warm, 'w').write('glslc cache filled by a run to frame %d\n' % WARMUP_FRAMES)
        notes.append('shader cache warmed')
    res['build'] = 'ok (%.0f s%s)' % (time.time() - t0, ': ' + ', '.join(notes) if notes else '')
    return True


def log_metrics(path):
    t = open(path, encoding='utf-8', errors='replace').read() if os.path.isfile(path) else ''
    m = {'problems': sorted({l[20:].strip() for l in t.splitlines() if '[warn ]' in l or '[error]' in l})}
    n = re.findall(r'native ([\d.]+)%', t)
    m['native'] = float(n[-1]) if n else -1.0
    g = re.findall(r'game instructions so far: (\d+)', t)
    m['instructions'] = int(g[-1]) if g else 0
    return m


def audio_stats(path):
    d = open(path, 'rb').read() if os.path.isfile(path) else b''
    i = d.find(b'data')
    pcm = d[i + 8:] if i >= 0 else b''
    n = len(pcm) // 2
    step = max(1, n // 400000)
    vals = struct.unpack('<%dh' % n, pcm[:n * 2])[::step] if n else ()
    peak = max((abs(v) for v in vals), default=0)
    rms = (sum(v * v for v in vals) / max(1, len(vals))) ** 0.5
    return {'seconds': round(n / 2 / 48000, 1), 'peak': peak, 'rms': round(rms, 1), 'sha1': hashlib.sha1(pcm).hexdigest()}


def checkpoint_dir(out, ver, name):
    return os.path.join(out, 'checkpoints', ver, name)


def run_scenario(ver, name, sc_def, cli, out, seed=0):
    last, every, first, build = sc_def[:4]
    needs, makes = (tuple(sc_def[5:7]) + (None, None))[:2]
    data = os.path.join(out, 'data', ver)
    run_dir = os.path.join(out, 'runs', ver, name)
    shutil.rmtree(run_dir, ignore_errors=True)
    os.makedirs(run_dir)
    shutil.rmtree(os.path.join(data, 'saves'), ignore_errors=True)   # every scenario starts without saves...
    if needs:   # ...or with its checkpoint's
        shutil.copytree(checkpoint_dir(out, ver, needs), os.path.join(data, 'saves'))
    script = build(ver)
    events, pokes = script if isinstance(script, tuple) else (script, [])
    open(os.path.join(run_dir, 'input.txt'), 'w').write(input_text(events))
    wav = os.path.join(run_dir, 'sound.wav')
    env = {'PEN_DETERMINISTIC': '1', 'PEN_HIDDEN': '1', 'PEN_EXIT_FRAME': str(last), 'PEN_INPUT_FILE': os.path.join(run_dir, 'input.txt'),
           'PEN_SCREENSHOT': os.path.join(run_dir, 'shot.bmp'), 'PEN_SCREENSHOT_EVERY': str(every),
           'PEN_SCREENSHOT_FROM': str(first), 'PEN_SCREENSHOT_COUNT': str((last - first) // every + 1),
           'PEN_AUDIO_WAV': wav}
    env['PEN_DEBUG_SET'], video = video_plan(ver, name, last, seed)
    if needs or makes:
        env['PEN_WEB_PICK'] = '0'
    if pokes:
        open(os.path.join(run_dir, 'pokes.txt'), 'w').write('\n'.join(pokes) + '\n')
        env['PEN_POKE_FILE'] = os.path.join(run_dir, 'pokes.txt')
    t0 = time.time()
    rc, txt = run([cli, '--data', data, '--cli', 'run', ver], env)
    sc = {'exit': rc, 'seconds': round(time.time() - t0, 1), 'shots': [], 'sha1': {}, 'colours': {},
          'reached_end': 'frame limit was reached' in txt, 'settings_seed': seed, 'video': video, 'checkpoint': needs,
          'expected_shots': ['shot_%05d.png' % f for f in range(first, last + 1, every)]}
    for f in sorted(os.listdir(run_dir)):
        if f.startswith('shot_') and f.endswith('.bmp'):
            png = f[:-4] + '.png'
            sc['sha1'][png], sc['colours'][png] = shrink(os.path.join(run_dir, f), os.path.join(run_dir, png))
            os.remove(os.path.join(run_dir, f))   # 6 MB each; the half-size PNG and the full picture's hash stay
            sc['shots'].append(png)
    log = os.path.join(data, 'logs', 'penguin.log')
    if os.path.isfile(log):
        shutil.copy(log, run_dir)
    open(os.path.join(run_dir, 'output.txt'), 'w', encoding='utf-8').write(txt)
    sc['metrics'] = log_metrics(os.path.join(run_dir, 'penguin.log'))
    sc['audio'] = audio_stats(wav)
    if os.path.isfile(wav):
        os.remove(wav)   # large; its level is kept
    json.dump(sc, open(os.path.join(run_dir, 'result.json'), 'w'), indent=1)
    print('  %-20s %-8s exit %d, %d shots, %.0f s, native %.3f%%' % (ver, name, rc, len(sc['shots']), sc['seconds'],
                                                                    sc['metrics']['native']), flush=True)
    return sc


def run_version(ver, args, out, cli):
    res = {'version': ver, 'scenarios': {}, 'build': ''}
    if not prepare(ver, cli, args, out, res):
        res['build'] = 'FAILED'
        return res
    res['skipped'] = {}
    for name, sc_def in scenarios().items():
        if sc_def[4] and ver not in sc_def[4]:
            continue
        if args.scenarios and name not in args.scenarios:
            continue
        needs, makes = (tuple(sc_def[5:7]) + (None, None))[:2]
        if needs and not os.path.isdir(checkpoint_dir(out, ver, needs)):
            res['skipped'][name] = 'no checkpoint "%s" (run the scenario that leaves it)' % needs
            print('  %-20s %-8s skipped: %s' % (ver, name, res['skipped'][name]), flush=True)
            continue
        sc = res['scenarios'][name] = run_scenario(ver, name, sc_def, cli, out, args.settings_seed)
        saves = os.path.join(out, 'data', ver, 'saves')
        dst = checkpoint_dir(out, ver, makes) if makes else None
        if dst and (args.accept or not os.path.isdir(dst)):
            found = [f for _, _, fs in os.walk(saves) for f in fs if f.endswith('.sav')]
            if health(sc) or not found:
                sc['checkpoint_made'] = 'not kept: %s' % ('the run failed' if found else 'no save written')
            else:
                shutil.rmtree(dst, ignore_errors=True)
                shutil.copytree(saves, dst)   # the game's save folder as it is, prinny00.sav included
                sc['checkpoint_made'] = makes
            print('  %-20s %-8s checkpoint %s: %s' % (ver, name, makes, sc['checkpoint_made']), flush=True)
    return res


def health(sc):
    """Problems that are bugs whatever the baseline says."""
    p = []
    if sc['exit'] != 0:
        p.append('exit code %d' % sc['exit'])
    if not sc['reached_end']:
        p.append('stopped before its last frame')
    missing = [s for s in sc['expected_shots'] if s not in sc['shots']]
    if missing:
        p.append('%d screenshots missing (first %s)' % (len(missing), missing[0]))
    if sc['shots'] and sc['colours'][sc['shots'][-1]] < 4:
        p.append('last picture is blank (%d colours)' % sc['colours'][sc['shots'][-1]])
    if sc['audio']['peak'] == 0:
        p.append('no sound at all')
    for line in sc['metrics']['problems'][:5]:
        p.append('log: ' + line)
    if len(sc['metrics']['problems']) > 5:
        p.append('log: %d more warnings or errors' % (len(sc['metrics']['problems']) - 5))
    return p


def compare(ver, name, sc, out):
    """Differences from the baseline: [(kind, text, shot or None)]; None when there is no baseline."""
    base = os.path.join(out, 'baseline', ver, name)
    cur = os.path.join(out, 'runs', ver, name)
    if not os.path.isfile(os.path.join(base, 'result.json')):
        return None
    old = json.load(open(os.path.join(base, 'result.json')))
    if old.get('settings_seed', -1) != sc['settings_seed']:   # another picture: nothing to compare
        return [('settings', 'the baseline was made with other picture settings (seed %s, this run %d): not compared'
                 % (old.get('settings_seed', 'none'), sc['settings_seed']), None)]
    ch = []
    for f in sorted(set(old['shots']) | set(sc['shots'])):
        if f not in old['shots'] or f not in sc['shots']:
            ch.append(('shot', '%s only in the %s run' % (f, 'new' if f in sc['shots'] else 'baseline'), None))
        elif old['sha1'][f] != sc['sha1'][f]:
            n = diff_image(os.path.join(base, f), os.path.join(cur, f), os.path.join(cur, 'diff_' + f))
            ch.append(('shot', '%s: %s pixels changed (of %s at half size)' % (f, n if n >= 0 else 'size', '518,400'), f))
    oa, na = old['audio'], sc['audio']
    if oa.get('sha1') != na['sha1']:
        ch.append(('sound', 'sound changed: rms %s -> %s, peak %s -> %s, %s -> %s s' % (
            oa['rms'], na['rms'], oa['peak'], na['peak'], oa['seconds'], na['seconds']), None))
    om, nm = old['metrics'], sc['metrics']
    if om['native'] >= 0 and nm['native'] >= 0 and nm['native'] < om['native'] - 0.05:
        ch.append(('code', 'native share %.3f%% -> %.3f%% (less recompiled code runs)' % (om['native'], nm['native']), None))
    return ch


def write_report(out, results, problems, changes, args):
    def rel(p):
        return os.path.relpath(p, out).replace(os.sep, '/')
    h = ['<!doctype html><meta charset="utf-8"><title>Penguin Explosion deep test</title><style>',
         'body{font:14px system-ui,sans-serif;margin:16px;background:#fff;color:#111}',
         '@media(prefers-color-scheme:dark){body{background:#151515;color:#ddd}td,th{border-color:#444!important}}',
         'table{border-collapse:collapse}td,th{border:1px solid #ccc;padding:4px 8px;text-align:left}',
         '.ok{color:#1a7f37}.ch{color:#b26b00}.bad{color:#d1242f;font-weight:600}',
         'img{width:320px;margin:2px}.row{display:flex;flex-wrap:wrap;gap:4px}</style>',
         '<h1>Penguin Explosion deep test</h1><p>%s · programs from %s</p>' % (time.strftime('%Y-%m-%d %H:%M'), html.escape(args.exe_dir))]
    names = list(scenarios())
    h.append('<table><tr><th>Version</th><th>Build</th>' + ''.join('<th>%s</th>' % n for n in names) + '</tr>')
    vers = [v for v in ORDER if v in results] + sorted(v for v in results if v not in ORDER)
    for ver in vers:
        r = results[ver]
        h.append('<tr><td>%s</td><td>%s</td>' % (ver, html.escape(r['build'])))
        for n in names:
            if n not in r['scenarios']:
                h.append('<td title="%s">%s</td>' % (html.escape(r.get('skipped', {}).get(n, '')), 'skipped' if n in r.get('skipped', {}) else '-'))
                continue
            p, c = problems.get((ver, n), []), changes.get((ver, n))
            cell = ('<span class="bad">FAIL</span>' if p else '<span class="ch">changed (%d)</span>' % len(c) if c
                    else '<span class="ok">new baseline</span>' if c is None else '<span class="ok">same</span>')
            h.append('<td><a href="#%s-%s">%s</a></td>' % (ver, n, cell))
        h.append('</tr>')
    h.append('</table>')
    for ver in vers:
        r = results[ver]
        if 'build_failed' in r:
            h.append('<h2 class="bad">%s: preparing failed</h2><pre>%s</pre>' % (ver, html.escape(r['build_failed'])))
        for n, sc in r['scenarios'].items():
            cur = os.path.join(out, 'runs', ver, n)
            m = sc['metrics']
            h.append('<h2 id="%s-%s">%s · %s</h2>' % (ver, n, ver, n))
            h.append('<p>exit %d · %d shots · %.0f s · sound %s s, rms %s, peak %s · native %.3f%% of %s game instructions</p>' % (
                sc['exit'], len(sc['shots']), sc['seconds'], sc['audio']['seconds'], sc['audio']['rms'], sc['audio']['peak'],
                m['native'], '{:,}'.format(m['instructions'])))
            h.append('<p>picture: %s</p>' % html.escape(sc.get('video', '')))
            if sc.get('checkpoint') or sc.get('checkpoint_made'):
                h.append('<p>saves: %s%s</p>' % ('from checkpoint ' + html.escape(sc['checkpoint']) if sc.get('checkpoint') else 'new game',
                                                  '; leaves checkpoint ' + html.escape(sc['checkpoint_made']) if sc.get('checkpoint_made') else ''))
            for p in problems.get((ver, n), []):
                h.append('<p class="bad">%s</p>' % html.escape(p))
            c = changes.get((ver, n)) or []
            for kind, text, shot in c:
                h.append('<p class="ch">%s</p>' % html.escape(text))
                if shot:
                    base = os.path.join(out, 'baseline', ver, n, shot)
                    h.append('<div class="row"><img src="%s" title="baseline"><img src="%s" title="now"><img src="%s" title="changed pixels"></div>'
                             % (rel(base), rel(os.path.join(cur, shot)), rel(os.path.join(cur, 'diff_' + shot))))
            if not c:
                h.append('<div class="row">' + ''.join('<img src="%s" title="%s">' % (rel(os.path.join(cur, s)), s)
                                                     for s in sc['shots'][::max(1, len(sc['shots']) // 8)]) + '</div>')
    open(os.path.join(out, 'report.html'), 'w', encoding='utf-8').write('\n'.join(h))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--games', default=os.path.join(ROOT, 'games'), help='folder with your dumps and keys')
    ap.add_argument('--exe-dir', default=os.path.join(ROOT, 'builds'), help='built Penguin Explosion (penguin-cli, penguin-tcc, tcc/)')
    ap.add_argument('--out', default=os.path.join(ROOT, 'recompiled', 'deep-test'))
    ap.add_argument('--only', help='game ids, e.g. prinny1-west-1.0.3,prinny2-west-1.0.0')
    ap.add_argument('--scenarios', help='scenarios, e.g. intro,stage1')
    ap.add_argument('--jobs', type=int, default=4, help='builds run at the same time (default 4)')
    ap.add_argument('--accept', action='store_true', help='make this run the baseline')
    ap.add_argument('--settings-seed', type=int, default=0,
                    help='picks the picture settings of every run (default 0); the baseline compares only with its own seed')
    args = ap.parse_args()
    args.scenarios = set(args.scenarios.split(',')) if args.scenarios else None
    args.games = os.path.abspath(args.games)
    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)

    bin_dir = os.path.join(out, 'bin')   # a private copy: never lock the user's builds\ programs
    shutil.rmtree(bin_dir, ignore_errors=True)
    os.makedirs(bin_dir)
    for n in ('penguin-cli' + EXE, 'penguin' + EXE, 'penguin-tcc' + EXE):
        src = os.path.join(args.exe_dir, n)
        if os.path.isfile(src) and not (n == 'penguin' + EXE and os.name == 'nt'):
            shutil.copy2(src, bin_dir)
    if os.path.isdir(os.path.join(args.exe_dir, 'tcc')):
        shutil.copytree(os.path.join(args.exe_dir, 'tcc'), os.path.join(bin_dir, 'tcc'))
    cli = os.path.join(bin_dir, ('penguin-cli' if os.name == 'nt' else 'penguin') + EXE)
    if not os.path.isfile(cli):
        print('no %s in %s: build Penguin Explosion first' % (os.path.basename(cli), args.exe_dir))
        return 2

    games = find_games(cli, args.games, out)
    if args.only:
        games = [g for g in games if g in args.only.split(',')]
    if not games:
        print('no supported games in %s' % args.games)
        return 2
    missing = [v for v in ORDER if v not in games and not args.only]
    print('builds: %s%s' % (', '.join(games), ' (missing: %s)' % ', '.join(missing) if missing else ''), flush=True)

    t0 = time.time()
    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as ex:
        futs = {v: ex.submit(run_version, v, args, out, cli) for v in games}
        results = {v: f.result() for v, f in futs.items()}

    problems, changes = {}, {}
    failed = False
    for ver, r in results.items():
        if 'build_failed' in r:
            failed = True
        for n, sc in r['scenarios'].items():
            problems[(ver, n)] = health(sc)
            changes[(ver, n)] = compare(ver, n, sc, out)
            failed |= bool(problems[(ver, n)])
    write_report(out, results, problems, changes, args)

    for ver in games:
        r = results[ver]
        print('%-20s build: %s' % (ver, r['build']))
        for n, sc in r['scenarios'].items():
            p, c = problems[(ver, n)], changes[(ver, n)]
            state = 'FAIL: ' + '; '.join(p) if p else ('changed: ' + '; '.join(t for _, t, _ in c[:3]) + (' ...' if len(c) > 3 else '')) if c \
                else 'new baseline' if c is None else 'same'
            print('%-20s %-8s %s' % ('', n, state))
        for n, why in r.get('skipped', {}).items():
            print('%-20s %-8s skipped: %s' % ('', n, why))
    print('\nreport: %s  (%.0f s)' % (os.path.join(out, 'report.html'), time.time() - t0))

    if args.accept or any(c is None for c in changes.values()):
        for ver, r in results.items():
            for n in r['scenarios']:
                # a new scenario's first healthy run starts its baseline; a failing run never does
                if args.accept or (changes[(ver, n)] is None and not problems[(ver, n)]):
                    dst = os.path.join(out, 'baseline', ver, n)
                    shutil.rmtree(dst, ignore_errors=True)
                    shutil.copytree(os.path.join(out, 'runs', ver, n), dst, ignore=shutil.ignore_patterns('diff_*'))
        print('baseline %s' % ('updated' if args.accept else 'started for new scenarios'))
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
