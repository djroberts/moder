#!/usr/bin/env python3
"""Generate keyboard multisamples in presets/Multisamples/Keys (stdlib only, deterministic).

Twenty keys, from plain synth to as realistic as additive / modal synthesis gets here. Everything is
built from sine partials with their own control-rate envelopes (plus filtered noise for mechanics):

  synth     ChipKeys, SquareKeys, SawStab, ResoPluck, HollowKeys, VelvetKeys
  digital   FMTine, FMGlass                 (two-operator FM spectra from Bessel functions)
  organ     DrawbarOrgan, ReedOrgan, PipeOrgan
  electric  TineEP, ReedEP, ElectricGrand   (pickup nonlinearity on the summed tone)
  plucked   Clav, Harpsichord               (pluck / pickup position combs)
  piano     HonkyTonk, FeltPiano, UprightPiano, ConcertGrand

The piano model: stiff-string inharmonic partials f_n = n f0 sqrt(1 + B n^2) with B rising up the
keyboard; two or three unison strings per note, slightly detuned so partials beat; two-stage decay
(prompt sound, then aftersound); hammer position comb and hardness low-pass; frequency-dependent
damping; soundboard / body response; hammer thump, key-bottom knock and soundboard knock; a small
quadratic term for phantom partials; a small room.

Sustained keys (synths, organs) are a baked attack followed by a seamless loop: the loop is a whole
number of periods of the note, every partial an exact harmonic of it and every detune a multiple of
1 / loop length, with all envelopes settled before the loop starts. The rest are one-shots that ring
out; the amp envelope's release in the preset acts as the damper.

48 kHz 24-bit mono FLAC. Synth / organ zones every 6 semitones (MIDI 24..96), the others every 4.

Usage: python3 tools/gen_keys.py [--out DIR] [Name ...]   (default: all keys)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, dc_block, fdn, midi_hz, seed_for, write_flac  # noqa: E402

CTRL = 32             # control-rate block (samples)
ATK = 1.2             # looped keys: seconds before the loop
LOOP_TARGET = 2.0     # looped keys: loop length aimed for
ROOTS6 = list(range(24, 97, 6))   # 13 zones
ROOTS4 = list(range(24, 97, 4))   # 19 zones


# ---------------------------------------------------------------- building blocks

def additive(partials, n, out=None):
    """partials: (freq Hz, amp(t) -> float, phase). Sine bank with per-block linear amplitude."""
    out = out or [0.0] * n
    cos, sin = math.cos, math.sin
    for f, amp, ph in partials:
        if f < 18 or f > 0.45 * SR:
            continue
        w = TAU * f / SR
        cw, sw = cos(w), sin(w)
        c, s = cos(ph), sin(ph)
        a0 = amp(0.0)
        quiet = 0
        for b in range(0, n, CTRL):
            a1 = amp((b + CTRL) / SR)
            e = min(b + CTRL, n)
            da = (a1 - a0) / CTRL
            a = a0
            for k in range(b, e):
                out[k] += a * s
                c, s = c * cw - s * sw, s * cw + c * sw
                a += da
            g = 1.5 - 0.5 * (c * c + s * s)       # keep the rotation on the unit circle
            c *= g
            s *= g
            quiet = quiet + 1 if abs(a0) < 2e-6 and abs(a1) < 2e-6 else 0
            if quiet > 64 and b > 0.2 * SR:
                break
            a0 = a1
    return out


def resonator_noise(n, rng, hz, q, tau, level, start=0.0, out=None):
    """Noise burst through a two-pole resonator, exponential decay; added into out."""
    out = out or [0.0] * n
    w = TAU * min(hz, 0.45 * SR) / SR
    r = math.exp(-w / (2 * q))
    c1, c2 = 2 * r * math.cos(w), r * r
    gain = (1 - r) * 2.0
    y1 = y2 = 0.0
    k0 = int(start * SR)
    for k in range(k0, min(n, k0 + int(tau * 9 * SR))):
        t = (k - k0) / SR
        x = rng.uniform(-1, 1) * math.exp(-t / tau) * (1 - math.exp(-t / 0.0004))
        y = gain * x + c1 * y1 - c2 * y2
        y2, y1 = y1, y
        out[k] += y * level
    return out


def lp2(f, fc, q):
    r = f / max(fc, 1.0)
    return 1.0 / math.sqrt((1 - r * r) ** 2 + (r / q) ** 2)


def lp4(f, fc, q):
    return lp2(f, fc, q) * lp2(f, fc, 0.707)


def peak(f, fc, gain, q):
    """Bump of (gain - 1) around fc, 1.0 elsewhere."""
    r = math.log2(max(f, 1.0) / fc)
    return 1 + (gain - 1) * math.exp(-(r * q) ** 2)


def ramp(t, ta):
    if t >= ta:
        return 1.0
    return 0.5 - 0.5 * math.cos(math.pi * t / ta)


def settle(t, tau):
    """exp(-t / tau) bent to reach exactly 0 at ATK (looped keys must be steady in the loop)."""
    if t >= ATK:
        return 0.0
    z = math.exp(-ATK / tau)
    return (math.exp(-t / tau) - z) / (1 - z)


def waveshape(x, fn):
    pk = max(abs(v) for v in x) or 1.0
    return [fn(v / pk) for v in x]


def finish(x, fade_s=None, room=0.0, room_size=0.7):
    if room > 0:
        x = fdn(x, mix=room, size=room_size, fb=0.76, damp=0.5)
    x = dc_block(x, cutoff=10.0)
    pk = max(abs(v) for v in x) or 1.0
    x = [v * 0.9 / pk for v in x]
    if fade_s:
        n = len(x)
        fade = min(n - 1, int(fade_s * SR))
        for k in range(n - fade, n):
            u = (n - k) / fade
            x[k] *= u * u
    return x


# ---------------------------------------------------------------- looped (synth / organ)

def loop_timing(fbase):
    """Base frequency snapped so the loop is whole periods; returns f, loop start, total length."""
    cycles = max(1, round(LOOP_TARGET * fbase))
    loop = round(cycles * SR / fbase)
    f = cycles * SR / loop
    start = int(ATK * SR)
    return f, start, start + loop, loop / SR


def det_step(loop_s, hz):
    """Nearest non-zero multiple of 1 / loop length to hz (loop-safe detune)."""
    return max(1, round(hz * loop_s)) / loop_s


def harm_amp(kind, h):
    if kind == "saw":
        return 1 / h
    if kind == "square":
        return 1 / h if h % 2 else 0.0
    if kind == "pulse25":
        return abs(math.sin(math.pi * h * 0.25)) / h
    if kind == "tri":
        return 1 / (h * h) if h % 2 else 0.0
    raise ValueError(kind)


def looped_subtractive(root, rng, kind, cutoff, q, amp_env, voices=(0.0,), detune_hz=0.0, hmax=80,
                       quant=None):
    f0, start, n, loop_s = loop_timing(midi_hz(root))
    partials = []
    dets = [det_step(loop_s, detune_hz) * v if v else 0.0 for v in voices]
    gv = 1 / len(voices)
    for d in dets:
        for h in range(1, hmax + 1):
            a = harm_amp(kind, h)
            f = h * (f0 + d)
            if a == 0 or f > 0.45 * SR:
                continue

            def amp(t, f=f, a=a):
                return a * gv * amp_env(t) * lp4(f, cutoff(t, f0), q(t))
            partials.append((f, amp, rng.random() * TAU))
    x = additive(partials, n)
    if quant:
        pk = max(abs(v) for v in x) or 1.0
        x = [round(v / pk * quant) / quant for v in x]
    return x, start


def r_chipkeys(root, rng):
    return looped_subtractive(
        root, rng, "pulse25", cutoff=lambda t, f0: 16000, q=lambda t: 0.707,
        amp_env=lambda t: ramp(t, 0.002) * (0.6 + 0.4 * settle(t, 0.18)), hmax=40, quant=15)


def r_squarekeys(root, rng):
    return looped_subtractive(
        root, rng, "square", cutoff=lambda t, f0: f0 * (1.6 + 14 * settle(t, 0.22)), q=lambda t: 1.3,
        amp_env=lambda t: ramp(t, 0.003) * (0.65 + 0.35 * settle(t, 0.4)))


def r_sawstab(root, rng):
    return looped_subtractive(
        root, rng, "saw", cutoff=lambda t, f0: f0 * (2.2 + 30 * settle(t, 0.12)), q=lambda t: 2.0,
        amp_env=lambda t: ramp(t, 0.002) * (0.5 + 0.5 * settle(t, 0.25)),
        voices=(0.0, 1.0, -1.0), detune_hz=0.9)


def r_hollowkeys(root, rng):
    def env(t):
        return ramp(t, 0.004) * (0.7 + 0.3 * settle(t, 0.3))
    x, start = looped_subtractive(
        root, rng, "square", cutoff=lambda t, f0: f0 * (3.5 + 3 * settle(t, 0.5)), q=lambda t: 3.2,
        amp_env=env, voices=(0.0, 1.0), detune_hz=0.5)
    return x, start


def r_velvetkeys(root, rng):
    f0, start, n, loop_s = loop_timing(midi_hz(root))
    d = det_step(loop_s, 0.6)
    partials = []
    for base, g in ((f0, 0.6), (f0 + d, 0.4)):
        for h in range(1, 9):
            sus = {1: 1.0, 2: 0.22, 3: 0.08}.get(h, 0.0)
            pl = 0.9 / (h * h)

            def amp(t, h=h, sus=sus, pl=pl, g=g):
                return g * ramp(t, 0.004) * (sus * (0.75 + 0.25 * settle(t, 0.5)) + pl * settle(t, 0.07 + 0.2 / h))
            partials.append((base * h, amp, rng.random() * TAU))
    return additive(partials, n), start


def r_drawbarorgan(root, rng):
    # drawbars 16' 5 1/3' 8' 4' 2 2/3' 2' 1 3/5' 1 1/3' 1'  at "888 600 040"-ish
    bars = [(0.5, 8), (1.5, 8), (1.0, 8), (2.0, 6), (3.0, 0), (4.0, 0), (5.0, 0), (6.0, 4), (8.0, 0)]
    fb, start, n, loop_s = loop_timing(midi_hz(root) * 0.5)
    f0 = fb * 2
    step = 1 / loop_s
    partials = []
    for ratio, lvl in bars:
        if lvl == 0:
            continue
        a = 10 ** ((lvl - 8) * 3 / 20)
        f = f0 * ratio
        if f > 6000:                      # tonewheel foldback: top wheels drop an octave
            f /= 2
        # tonewheel gears are not exact ratios: a loop-safe offset of a step or two
        off = step * rng.choice((-1, 0, 0, 1)) if ratio > 1 else 0.0
        partials.append((f + off, lambda t, a=a: a * ramp(t, 0.006), rng.random() * TAU))
        # wheel impurity: a faint 3rd harmonic of each wheel
        partials.append((3 * f + 3 * off, lambda t, a=a: 0.02 * a * ramp(t, 0.006), rng.random() * TAU))
    x = additive(partials, n)
    # key click: contact bounce, a bright burst in the first few ms
    for hz in (1800, 3500, 6000):
        resonator_noise(n, rng, hz, 1.5, 0.004, 0.5, out=x)
    return x, start


def r_reedorgan(root, rng):
    f0, start, n, loop_s = loop_timing(midi_hz(root))
    d = det_step(loop_s, 1.1)            # celeste rank beats against the main reed
    partials = []
    for base, g in ((f0, 0.6), (f0 + d, 0.45)):
        for h in range(1, 40):
            f = base * h
            if f > 0.42 * SR:
                break
            a = g / h ** 0.75 * peak(f, 1400, 2.2, 1.2) * lp2(f, 5000, 0.7)
            partials.append((f, lambda t, a=a: a * ramp(t, 0.07), rng.random() * TAU))
    x = additive(partials, n)
    resonator_noise(n, rng, 2500, 0.8, 0.05, 0.08, out=x)   # bellows air on the speak
    return x, start


def r_pipeorgan(root, rng):
    fb, start, n, loop_s = loop_timing(midi_hz(root))
    partials = []
    diap = [1.0, 0.45, 0.28, 0.16, 0.11, 0.07, 0.05, 0.035, 0.025, 0.018]
    for rank, g in ((1, 1.0), (2, 0.55), (4, 0.3)):             # 8', 4', 2'
        for h, a in enumerate(diap, start=1):
            m = rank * h
            f = fb * m
            if f > 0.42 * SR:
                break
            chiff = 1.6 if 2 <= m <= 6 else 0.0

            def amp(t, a=a * g, chiff=chiff, m=m):
                speak = ramp(t, 0.03 + 0.02 / m)
                return a * speak + a * chiff * settle(t, 0.025) * (1 - math.exp(-t / 0.004))
            partials.append((f, amp, rng.random() * TAU))
    x = additive(partials, n)
    resonator_noise(n, rng, min(5 * fb, 9000), 2.0, 0.03, 0.35, out=x)   # wind chiff
    return x, start


# ---------------------------------------------------------------- one-shots

def r_resopluck(root, rng):
    f0 = midi_hz(root)
    n = int(3.0 * SR)
    t60 = 1.8 * (261.6 / f0) ** 0.3
    partials = []
    for h in range(1, 120):
        f = h * f0
        if f > 0.42 * SR:
            break

        def amp(t, f=f, h=h):
            fc = f0 * (1.3 + 26 * math.exp(-t / 0.11))
            return (1 / h) * ramp(t, 0.0015) * math.exp(-6.91 * t / t60) * lp4(f, fc, 5.0)
        partials.append((f, amp, 0.0))
    return finish(additive(partials, n), fade_s=0.5, room=0.08)


_BESSEL = None


def bessel(k, x):
    """J_k(x) for 0 <= k <= 24, 0 <= x <= 12, from a table."""
    global _BESSEL
    if _BESSEL is None:
        step = 0.005
        _BESSEL = []
        for kk in range(25):
            row = []
            for i in range(int(12 / step) + 2):
                xx = i * step
                s = 0.0
                for m in range(40):
                    s += (-1) ** m * (xx / 2) ** (2 * m + kk) / (math.factorial(m) * math.factorial(m + kk))
                row.append(s)
            _BESSEL.append(row)
    i = x / 0.005
    j = int(i)
    fr = i - j
    row = _BESSEL[k]
    return row[j] * (1 - fr) + row[j + 1] * fr


def fm_pair(fc, fm, index, env, kmax=14, out=None):
    """Spectrum of sin(wc t + I(t) sin(wm t)) as partials, sidebands folded and merged by frequency."""
    comps = {}
    for k in range(-kmax, kmax + 1):
        f = fc + k * fm
        sign = 1.0
        if f < 0:
            f, sign = -f, -1.0
        key = round(f, 3)
        comps.setdefault(key, []).append((abs(k), sign * (-1 if k < 0 and k % 2 else 1)))
    out = out if out is not None else []
    for f, terms in comps.items():
        def amp(t, terms=terms):
            i = min(index(t), 11.9)
            return env(t) * sum(s * bessel(k, i) for k, s in terms)
        out.append((f, amp, 0.0))
    return out


def r_fmtine(root, rng):
    f0 = midi_hz(root)
    n = int(5.0 * SR)
    t60 = 5.0 * (261.6 / f0) ** 0.45
    scale = min(1.0, (523.0 / f0) ** 0.5)
    parts = fm_pair(f0, f0, lambda t: scale * (0.25 + 2.6 * math.exp(-t / 0.3)),
                    lambda t: ramp(t, 0.002) * math.exp(-6.91 * t / t60))
    parts = fm_pair(f0, 14 * f0, lambda t: 1.8 * scale * math.exp(-t / 0.05),
                    lambda t: 0.35 * ramp(t, 0.001) * math.exp(-t / 0.25), kmax=4, out=parts)
    return finish(additive(parts, n), fade_s=1.0, room=0.08)


def r_fmglass(root, rng):
    f0 = midi_hz(root)
    n = int(6.0 * SR)
    t60 = 6.0 * (261.6 / f0) ** 0.4
    scale = min(1.0, (523.0 / f0) ** 0.4)
    parts = fm_pair(f0, 3.5 * f0, lambda t: scale * (0.4 + 2.2 * math.exp(-t / 0.7)),
                    lambda t: ramp(t, 0.002) * math.exp(-6.91 * t / t60), kmax=10)
    parts = fm_pair(2 * f0 * 1.0011, 2 * f0 * 1.0011, lambda t: 0.6 * scale * math.exp(-t / 0.2),
                    lambda t: 0.25 * ramp(t, 0.001) * math.exp(-6.91 * t / (0.4 * t60)), kmax=6, out=parts)
    return finish(additive(parts, n), fade_s=1.2, room=0.12)


def r_tineep(root, rng):
    f0 = midi_hz(root)
    t60 = 9.0 * (261.6 / f0) ** 0.55
    length = max(3.0, min(8.0, 0.7 * t60))
    n = int(length * SR)
    parts = []
    tine = [(1.0, 1.0, 1.0), (2.0, 0.06, 0.5), (3.0, 0.02, 0.3)]   # ratio, level, decay factor
    for r, a, dk in tine:
        f = f0 * r * (1 + rng.uniform(-0.0005, 0.0005))
        parts.append((f, lambda t, a=a, dk=dk: a * ramp(t, 0.0015) * math.exp(-6.91 * t / (t60 * dk)), 0.0))
    bell = 7.1 + rng.uniform(-0.1, 0.1)                                   # tine's clangy cantilever mode
    parts.append((f0 * bell, lambda t: 0.22 * math.exp(-t / (0.06 + 0.1 * (261.6 / f0) ** 0.5)), 0.0))
    x = additive(parts, n)
    # pickup: asymmetric, so the tone barks on the attack and sweetens as it decays
    off = 0.45
    x = waveshape(x, lambda v: math.tanh(1.9 * (v + off)) - math.tanh(1.9 * off))
    resonator_noise(n, rng, 600, 1.2, 0.012, 0.25, out=x)               # hammer tip thunk
    return finish(x, fade_s=0.3 * length, room=0.06)


def r_reedep(root, rng):
    f0 = midi_hz(root)
    t60 = 5.5 * (261.6 / f0) ** 0.6
    length = max(2.5, min(6.5, 0.7 * t60))
    n = int(length * SR)
    parts = []
    for h, a in ((1, 1.0), (2, 0.18), (3, 0.06), (6.27, 0.08)):
        f = f0 * h
        dk = 1.0 if h == 1 else 0.35
        parts.append((f, lambda t, a=a, dk=dk: a * ramp(t, 0.002) * math.exp(-6.91 * t / (t60 * dk)), 0.0))
    x = additive(parts, n)
    # electrostatic pickup: hard bark when loud, nearly clean when soft
    x = waveshape(x, lambda v: math.tanh(2.6 * v + 0.5 * v * v))
    resonator_noise(n, rng, 900, 1.0, 0.008, 0.15, out=x)
    return finish(x, fade_s=0.3 * length, room=0.07)


def plucked(root, rng, pluck, pickups, t60_mid, bright, choirs, noise, room, B=0.00002, length_max=8.0):
    f0 = midi_hz(root)
    t60 = t60_mid * (261.6 / f0) ** 0.55
    length = max(2.5, min(length_max, 0.75 * t60))
    n = int(length * SR)
    parts = []
    for ratio, cents, g in choirs:
        fs = f0 * ratio * 2 ** ((cents + rng.uniform(-0.6, 0.6)) / 1200)
        for h in range(1, 90):
            f = h * fs * math.sqrt(1 + B * h * h)
            if f > 0.42 * SR:
                break
            a = g * abs(math.sin(math.pi * h * pluck)) / h ** bright
            a *= sum(pg * abs(math.sin(math.pi * h * pp)) for pp, pg in pickups) if pickups else 1.0
            if a < 1e-4:
                continue
            tn = t60 / (1 + (f / 1800) ** 1.5)
            parts.append((f, lambda t, a=a, tn=tn: a * ramp(t, 0.0008) * math.exp(-6.91 * t / tn),
                          rng.random() * TAU))
    x = additive(parts, n)
    for hz, lv, tau in noise:
        resonator_noise(n, rng, hz, 1.2, tau, lv, out=x)
    return finish(x, fade_s=0.3 * length, room=room)


def r_clav(root, rng):
    return plucked(root, rng, pluck=0.11, pickups=[(0.07, 0.6), (0.18, 0.5)], t60_mid=2.6, bright=0.75,
                   choirs=[(1.0, 0.0, 1.0)], noise=[(3000, 0.12, 0.003), (180, 0.08, 0.01)], room=0.05,
                   B=0.00004, length_max=4.0)


def r_harpsichord(root, rng):
    return plucked(root, rng, pluck=0.12, pickups=None, t60_mid=7.0, bright=0.6,
                   choirs=[(1.0, 0.0, 1.0), (1.0, 2.5, 0.8), (2.0, -1.5, 0.35)],
                   noise=[(4200, 0.2, 0.002), (1200, 0.1, 0.006)], room=0.16, B=0.00003, length_max=9.0)


# ---------------------------------------------------------------- pianos

PIANOS = {
    # B at C4, hammer hardness (x f0, at C4), hammer position, unisons, detune (cents), T60 at C4,
    # prompt / aftersound mix, damping, body bumps, thump level, nonlinearity, room, length cap
    "HonkyTonk": dict(B=0.0006, hard=14, beta=1 / 7, strings=2, detune=14, t60=7, prompt=0.55,
                      damp=1.4, body=[(250, 1.8, 2.0), (1100, 1.6, 2.0)], thump=0.5, nl=0.05,
                      room=0.12, size=0.6, length=8.0),
    "FeltPiano": dict(B=0.0004, hard=3.5, beta=1 / 8, strings=2, detune=1.2, t60=6, prompt=0.7,
                      damp=2.2, body=[(180, 1.5, 2.0)], thump=1.0, nl=0.02, room=0.08, size=0.5,
                      length=7.0, felt=True),
    "UprightPiano": dict(B=0.00055, hard=10, beta=1 / 8, strings=3, detune=1.5, t60=9, prompt=0.65,
                         damp=1.2, body=[(220, 1.7, 2.2), (900, 1.4, 2.0)], thump=0.6, nl=0.03,
                         room=0.12, size=0.6, length=9.0),
    "ElectricGrand": dict(B=0.0007, hard=16, beta=1 / 9, strings=2, detune=2.5, t60=6, prompt=0.5,
                          damp=1.8, body=[(1500, 1.8, 1.5)], thump=0.3, nl=0.10, room=0.0, size=0.5,
                          length=6.0, pickup=True),
    "ConcertGrand": dict(B=0.0003, hard=12, beta=1 / 8, strings=3, detune=0.9, t60=13, prompt=0.6,
                         damp=0.9, body=[(110, 1.4, 1.5), (420, 1.3, 1.8), (2600, 1.2, 1.2)], thump=0.45,
                         nl=0.035, room=0.16, size=0.9, length=12.0),
}


def piano(name, root, rng):
    P = PIANOS[name]
    f0 = midi_hz(root)
    semis = root - 60
    B = max(0.0001, P["B"] * 2 ** (semis / 12 * 0.9))
    t60_1 = P["t60"] * (261.6 / f0) ** 0.6
    length = max(3.0, min(P["length"], 0.8 * t60_1))
    n = int(length * SR)
    fc = P["hard"] * 261.6 * (f0 / 261.6) ** 0.55           # hammers are harder (relatively) in the bass
    strings = 1 if root >= 100 else (2 if root < 32 else P["strings"])
    parts = []
    for h in range(1, 80):
        fh = h * f0 * math.sqrt(1 + B * h * h)
        if fh > 0.42 * SR:
            break
        pos = 0.12 + 0.88 * abs(math.sin(math.pi * h * P["beta"]))
        ham = 1 / (1 + (fh / fc) ** (3 if P.get("felt") else 2))
        body = 1.0
        for bf, bg, bq in P["body"]:
            body *= peak(fh, bf, bg, bq)
        if P.get("pickup"):
            body *= lp2(fh, 4500, 1.1)
        a = pos * ham * body / h ** 0.55 * rng.uniform(0.85, 1.15)
        if a < 3e-4:
            continue
        tn = 1 / (1 / t60_1 + P["damp"] * 0.06 * (fh / 1000) ** 2 + 0.03 * (h - 1) / 20)
        t_prompt = max(0.08, tn * 0.22)
        t_after = tn * 1.5
        m = P["prompt"]
        tc = 0.0008 + 0.0015 * (261.6 / f0) ** 0.3 * (2.5 if P.get("felt") else 1.0)
        for s in range(strings):
            cents = 0.0 if strings == 1 else P["detune"] * (s - (strings - 1) / 2) / max(1, strings - 1) * 2
            cents += rng.uniform(-0.25, 0.25) * P["detune"]
            f = fh * 2 ** (cents / 1200)
            g = a / strings

            def amp(t, g=g, tp=t_prompt, ta=t_after, tc=tc):
                return g * (1 - math.exp(-t / tc)) * (m * math.exp(-6.91 * t / tp) + (1 - m) * math.exp(-6.91 * t / ta))
            parts.append((f, amp, rng.uniform(-0.3, 0.3)))
    x = additive(parts, n)
    # phantom partials (longitudinal coupling): a little quadratic term
    pk = max(abs(v) for v in x) or 1.0
    nl = P["nl"]
    x = [v + nl * (v / pk) * v for v in x]
    pk = max(abs(v) for v in x) or 1.0
    th = P["thump"] * pk
    resonator_noise(n, rng, min(8 * f0, 3000), 0.9, 0.006, 0.4 * th, out=x)       # hammer felt on string
    resonator_noise(n, rng, 95, 3.0, 0.035, 0.5 * th, out=x)                      # key bottoming out
    for _ in range(4):                                                            # soundboard knock
        resonator_noise(n, rng, rng.uniform(70, 480), 6.0, 0.05, 0.12 * th, out=x)
    if P.get("felt"):
        resonator_noise(n, rng, 1600, 0.7, 0.02, 0.06 * th, out=x)               # felt / action noise
    return finish(x, fade_s=0.35 * length, room=P["room"], room_size=P["size"])


# ---------------------------------------------------------------- registry

LOOPED = {
    "ChipKeys": (r_chipkeys, "25% pulse, 4-bit-ish quantised, plucky level drop"),
    "SquareKeys": (r_squarekeys, "square through a resonant 24 dB lowpass with a plucky envelope"),
    "SawStab": (r_sawstab, "three detuned saws, fast bright filter envelope into a held tone"),
    "HollowKeys": (r_hollowkeys, "two squares through a low resonant lowpass: hollow, woody"),
    "VelvetKeys": (r_velvetkeys, "bright pluck decaying into a soft chorused sine"),
    "DrawbarOrgan": (r_drawbarorgan, "tonewheel drawbars 888 600 040, wheel impurity, foldback, key click"),
    "ReedOrgan": (r_reedorgan, "harmonium: two beating reeds, nasal body, bellows air"),
    "PipeOrgan": (r_pipeorgan, "principal 8' 4' 2' with a wind chiff on the speak"),
}
ONESHOT = {
    "ResoPluck": (r_resopluck, "saw through a resonant peak sweeping down: classic synth pluck"),
    "FMTine": (r_fmtine, "two-operator FM electric piano: 1:1 body plus a 1:14 tine ding"),
    "FMGlass": (r_fmglass, "FM 1:3.5 glassy keys with a 2:2 shimmer"),
    "TineEP": (r_tineep, "tine electric piano: tine and clangy overtone into an asymmetric pickup"),
    "ReedEP": (r_reedep, "reed electric piano: steel reed into an electrostatic pickup that barks"),
    "Clav": (r_clav, "struck string with two pickups near the end: funky, bright, short"),
    "Harpsichord": (r_harpsichord, "two 8' choirs and a 4', quill pluck, soundboard room"),
}
for _p, _d in (("HonkyTonk", "bar-room upright, unisons a wide 14 cents apart"),
               ("FeltPiano", "felt between hammer and strings: soft, intimate, action noise"),
               ("UprightPiano", "upright: stiffer strings, boxy body, three unisons"),
               ("ElectricGrand", "electro-acoustic grand: short strings into pickups, bright and dry"),
               ("ConcertGrand", "concert grand: stiff strings, three unisons, two-stage decay, hammer, "
                                "soundboard, phantom partials, hall")):
    ONESHOT[_p] = ((lambda root, rng, _p=_p: piano(_p, root, rng)), _d)

ORDER = ["ChipKeys", "SquareKeys", "SawStab", "ResoPluck", "HollowKeys", "VelvetKeys", "FMTine", "FMGlass",
         "DrawbarOrgan", "ReedOrgan", "PipeOrgan", "TineEP", "ReedEP", "ElectricGrand", "Clav",
         "Harpsichord", "HonkyTonk", "FeltPiano", "UprightPiano", "ConcertGrand"]


def roots_for(name):
    return ROOTS6 if name in LOOPED or name == "ResoPluck" or name.startswith("FM") else ROOTS4


def render_zone(job):
    name, idx, root, out_dir = job
    rng = random.Random(seed_for(name, root))
    if name in LOOPED:
        x, ls = LOOPED[name][0](root, rng)
        x = finish(x)
    else:
        x, ls = ONESHOT[name][0](root, rng), None
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), ls


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Keys"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or ORDER
    for nme in names:
        if nme not in ORDER:
            raise SystemExit(f"unknown key '{nme}' (have: {', '.join(ORDER)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(roots_for(nme), start=1)]
    jobs.sort(key=lambda j: (j[0] not in PIANOS, j[2]))      # slow ones first
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs)

    for nme in names:
        looped = nme in LOOPED
        desc = (LOOPED if looped else ONESHOT)[nme][1]
        lines = [f"// {nme}: {desc}. Generated by tools/gen_keys.py.",
                 "// Attack baked in, seamless sustain loop. Suggested amp envelope: attack 0, sustain full, "
                 "release ~0.1 s." if looped else
                 "// One-shots that ring out. Suggested amp envelope: attack 0, sustain full, release ~0.3 s "
                 "(the damper).",
                 "", "<group>"]
        roots = roots_for(nme)
        half = (roots[1] - roots[0]) // 2
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - half
            hi = 127 if idx == len(roots) else root + (roots[1] - roots[0]) - half - 1
            line = (f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} "
                    f"offset=0 end={length - 1} ")
            line += (f"loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}" if looped
                     else "loop_mode=one_shot")
            lines.append(line)
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
