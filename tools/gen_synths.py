#!/usr/bin/env python3
"""Generate synth multisamples in presets/Multisamples/Synth (stdlib only, deterministic).

Twenty synths, each built a different way. Sustained ones have a baked attack followed by a seamless
loop; the two one-shots ring out:

  PolyBrass       detuned saws through a driven ladder with a brassy filter swell ("bwah")
  StringMachine   divide-down saws and a pulse through a three-line BBD-style ensemble
  HyperSaw        seven detuned saws plus an octave layer through a slow six-stage phaser
  TranceGate      supersaw chopped by a 32-step gate pattern, every hit plucking the filter
  Wobble          saw and sub square into a screaming ladder, LFO rate stepping 2 > 4 > 6 > 8 per bar
  ArpMachine      baked 16-step arpeggio (octaves, fifths, minor third) with accents and a dotted echo
  SampleHold      resonant ladder driven by a repeating random sample-and-hold: computer bleeps
  PolyMod         filter envelope and a triangle at 3x bending a saw's pitch and cutoff: snarl and clang
  PhaseDistort    phase-distortion resonance windows, the resonance sweeping like a filter
  VectorSynth     four sources (soft, saw, thin pulse, FM) mixed by a joystick circling once per loop
  DigitalWave     8-bit stepped wavetable scanning harsh frames without interpolation
  FMMorph         three-operator FM stack, both indices and the feedback morphing on separate LFOs
  Jetstream       saw pair through a deep feedback flanger sweeping the comb across the spectrum
  GlitchSlicer    a filtered saw / pulse chopped into 16 slices: stutters, reverses, octave jumps, gaps
  NoiseTone       white noise through a tuned feedback comb: a pitched, breathing, metallic tone
  HarmonicBloom   48 additive harmonics blooming in one by one, a spectral peak and odd / even sweep
  DualPeak        saw and pulse through two screaming resonant peaks moving in opposite directions
  TapeChord       major-seventh chord memory with tape wow, flutter, saturation and hiss
  ChordStab       one-shot minor-ninth rave stab, filter snapping shut, in a small room
  SynthPluck      one-shot resonant pluck with a dotted-eighth ping-pong-style echo

Loops: a whole number of periods of the note (chords: of the chord's common base frequency), ~2 s
(~4 s for the pattern synths) after a 1 s attack; every LFO / step / detune rate is locked to the loop
and a 0.1 s crossfade is baked into the end for what is left. 13 zones rooted every 6 semitones
(MIDI 24..96, covering keys 0..127), 48 kHz 24-bit mono FLAC.

Usage: python3 tools/gen_synths.py [--out DIR] [Name ...]   (default: all synths)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_basses import ladder  # noqa: E402
from gen_leads import (ATK, amp_env, bake, drive, freqs, lowpass1, mix, pulse, ramp, saw, settle,  # noqa: E402
                       sine, svf_bp, tri)
from gen_pads import SR, TAU, dc_block, fdn, midi_hz, polyblep, seed_for, write_flac  # noqa: E402

ROOTS = list(range(24, 97, 6))
NYQ = 0.42 * SR


class Z:
    """Zone timing: f0 snapped so the loop is whole periods of fbase = f0 * base_ratio.

    loop_target None makes a one-shot of `length` seconds."""

    def __init__(self, root, base_ratio=1.0, loop_target=2.0, length=None):
        self.root = root
        if loop_target is None:
            self.f0 = midi_hz(root)
            self.loop = None
            self.start = None
            self.n = int(length * SR)
            self.loop_s = 1.0
            return
        fb = midi_hz(root) * base_ratio
        cycles = max(2, round(loop_target * fb))
        self.loop = round(cycles * SR / fb)
        self.f0 = cycles * SR / self.loop / base_ratio
        self.start = int(ATK * SR)
        self.n = self.start + self.loop
        self.loop_s = self.loop / SR

    def rate(self, hz):
        """Nearest loop-safe LFO rate to hz (at least one cycle per loop)."""
        return max(1, round(hz * self.loop_s)) / self.loop_s

    def lock(self, hz):
        """Nearest loop-safe offset to hz (may be 0)."""
        return round(hz * self.loop_s) / self.loop_s


def mod_delay(x, delay_ms_fn, every=4):
    """Read x through a time-varying fractional delay (delay_ms_fn(t) in ms)."""
    n = len(x)
    out = [0.0] * n
    d = 0.0
    for i in range(n):
        if i % every == 0:
            d = delay_ms_fn(i / SR) * SR / 1000
        r = i - d
        if r < 0:
            continue
        a = int(r)
        f = r - a
        b = a + 1 if a + 1 < n else a
        out[i] = x[a] * (1 - f) + x[b] * f
    return out


def ensemble(z, x, wet=0.6, base_ms=9.0):
    """Three BBD-style lines, each with a slow and a fast loop-locked LFO 120 degrees apart."""
    slow, fast = z.rate(0.6), z.rate(6.0)
    acc = [0.0] * len(x)
    for k in range(3):
        p = k * TAU / 3
        y = mod_delay(x, lambda t, p=p: base_ms + 2.6 * math.sin(TAU * slow * t + p)
                      + 0.35 * math.sin(TAU * fast * t + p * 1.7))
        for i, v in enumerate(y):
            acc[i] += v / 3
    return [x[i] * (1 - 0.5 * wet) + acc[i] * wet for i in range(len(x))]


def phaser(z, x, rate_hz=0.25, lo=250.0, hi=5000.0, stages=6, fb=0.55, wet=0.5):
    r = z.rate(rate_hz)
    st_x = [0.0] * stages
    st_y = [0.0] * stages
    out = [0.0] * len(x)
    last = 0.0
    a = 0.0
    for i, v in enumerate(x):
        if i % 8 == 0:
            u = 0.5 - 0.5 * math.cos(TAU * r * i / SR)
            fc = lo * (hi / lo) ** u
            tn = math.tan(math.pi * fc / SR)
            a = (tn - 1) / (tn + 1)
        s = v + fb * last
        for k in range(stages):
            y = a * s + st_x[k] - a * st_y[k]
            st_x[k] = s
            st_y[k] = y
            s = y
        last = s
        out[i] = v * (1 - wet) + s * wet
    return out


def echo(x, delay_s, fb=0.4, wet=0.4, damp_hz=3500.0):
    d = max(1, int(delay_s * SR))
    buf = [0.0] * len(x)
    a = 1 - math.exp(-TAU * damp_hz / SR)
    lp = 0.0
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        tap = buf[i - d] if i >= d else 0.0
        lp += a * (tap - lp)
        buf[i] = v + fb * lp
        out[i] = v + wet * lp
    return out


def periodic_noise(z, rng, n=None):
    """Noise that repeats every loop, so a time-invariant filter of it loops seamlessly."""
    base = [rng.uniform(-1, 1) for _ in range(z.loop)]
    n = n or z.n
    return [base[i % z.loop] for i in range(n)]


def detuned(z, fr, cents, rng):
    """Saws at loop-locked offsets near the given detunes (cents at the zone pitch)."""
    voices = []
    for c in cents:
        hz = z.lock(z.f0 * (2 ** (c / 1200) - 1))
        voices.append(saw(fr, mult=1 + hz / z.f0, ph=rng.random()))
    return mix(*[(v, 1 / len(voices)) for v in voices])


# ---------------------------------------------------------------- the synths

def s_polybrass(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=7, delay=0.6, scoop_st=-0.7, scoop_s=0.04)
    x = detuned(z, fr, [-9, 0, 8], rng=rng)
    x = mix((x, 0.85), (pulse(fr, 0.5, mult=0.5), 0.2))

    def cut(t):
        sw = ramp(t, 0.12) * (0.45 + 0.55 * settle(t, 0.25))
        return z.f0 * (1.2 + 9 * sw) + 350
    x = ladder(x, cut, lambda t: 0.6, drive=1.9)
    return z, amp_env(z, x, att=0.03, peak=1.1, sus=0.9, tau=0.2)


def s_stringmachine(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=0)
    r = z.rate(0.4)
    pw = [0.5 + 0.3 * math.sin(TAU * r * i / SR) for i in range(z.n)]
    x = mix((saw(fr), 0.5), (saw(fr, mult=2.0), 0.35), (pulse(fr, pw), 0.25))
    x = lowpass1(lowpass1(x, min(9000, z.f0 * 20)), 6500)
    x = ensemble(z, x, wet=0.75)
    x = ensemble(z, x, wet=0.35, base_ms=14.0)
    return z, amp_env(z, x, att=0.35, peak=1.0, sus=1.0)


def supersaw(z, fr, rng):
    lay = detuned(z, fr, [-34, -21, -9, 0, 10, 23, 36], rng=rng)
    oct_ = detuned(z, [f * 2 for f in fr], [-17, -5, 6, 18], rng=rng)
    return mix((lay, 0.8), (oct_, 0.35), (sine(fr, mult=0.5), 0.15))


def s_hypersaw(root, rng):
    z = Z(root, loop_target=4.0)
    fr = freqs(z, vib_ct=6, delay=0.7)
    x = supersaw(z, fr, rng)
    x = phaser(z, x, rate_hz=0.25)
    x = ladder(x, lambda t: z.f0 * (5 + 25 * settle(t, 0.2)) + 4500, lambda t: 0.3, drive=1.2)
    return z, amp_env(z, x, att=0.01, peak=1.15, sus=1.0, tau=0.3)


GATE = [1, 0, 1, 1, 0, 1, 1, 0, 1, 0, 1, 1, 1, 0, 1, 0,
        1, 0, 1, 1, 0, 1, 0, 1, 1, 0, 1, 1, 0, 1, 1, 1]


def s_trancegate(root, rng):
    z = Z(root, loop_target=4.0)
    fr = freqs(z, vib_ct=0)
    x = supersaw(z, fr, rng)
    step = z.loop_s / 32

    def pos(t):
        k = int(t / step)
        return GATE[k % 32], t - k * step
    x = ladder(x, lambda t: z.f0 * 2 + 600 + 7000 * (math.exp(-pos(t)[1] / 0.05) if pos(t)[0] else 0.1),
               lambda t: 1.4, drive=1.6)
    out = [0.0] * z.n
    for i, v in enumerate(x):
        on, u = pos(i / SR)
        g = 0.0
        if on:
            g = min(1.0, u / 0.003) * (0.55 + 0.45 * math.exp(-u / 0.04))
            rel = step * 0.72
            if u > rel:
                g *= max(0.0, 1 - (u - rel) / (step * 0.2))
        out[i] = v * g
    return z, out


def s_wobble(root, rng):
    z = Z(root, loop_target=4.0)
    fr = freqs(z, vib_ct=0)
    x = mix((saw(fr), 0.6), (pulse(fr, 0.5, mult=0.5), 0.25), (saw(fr, mult=1 + z.lock(0.7) / z.f0), 0.4))
    seg = z.loop_s / 4
    counts = [2, 4, 6, 8]

    def lfo(t):
        k = int(t / seg)
        c = counts[k % 4]
        u = (t - k * seg) / seg
        return 0.5 - 0.5 * math.cos(TAU * c * u)
    x = ladder(x, lambda t: z.f0 * 1.2 + 120 + 5000 * lfo(t) ** 2, lambda t: 2.9, drive=2.6)
    x = drive(x, 2.2)
    return z, amp_env(z, x, att=0.005, peak=1.0, sus=1.0)


ARP = [0, 12, 7, 0, 15, 12, 7, 19, 0, 12, 10, 7, 3, 12, 7, 24]
ACC = [1, 0, 0, 1, 0, 0, 1, 0, 1, 0, 0, 1, 0, 1, 0, 0]


def s_arpmachine(root, rng):
    z = Z(root, loop_target=2.0)
    step = z.loop_s / 16
    notes = [n - 12 if root >= 78 and n > 12 else n for n in ARP]
    out = [0.0] * z.n
    ph = ph2 = 0.0
    last = -1
    for i in range(z.n):
        t = i / SR
        k = int(t / step)
        if k != last:                       # phase reset per step: the pattern repeats exactly
            ph = ph2 = 0.0
            last = k
        f = z.f0 * 2 ** (notes[k % 16] / 12)
        dt = f / SR
        ph += dt
        if ph >= 1.0:
            ph -= 1.0
        ph2 += dt * 1.003
        if ph2 >= 1.0:
            ph2 -= 1.0
        out[i] = 0.6 * ((2 * ph - 1) - polyblep(ph, dt)) + 0.4 * ((2 * ph2 - 1) - polyblep(ph2, dt * 1.003))

    def stepinfo(t):
        k = int(t / step)
        return t - k * step, ACC[k % 16]
    out = ladder(out, lambda t: z.f0 * 1.5 + 300 + (6000 if stepinfo(t)[1] else 2800)
                 * math.exp(-stepinfo(t)[0] / 0.045), lambda t: 2.5, drive=2.0)
    for i in range(z.n):
        u, a = stepinfo(i / SR)
        out[i] *= min(1.0, u / 0.002) * (0.35 + (0.65 if a else 0.45) * math.exp(-u / 0.09))
    out = echo(out, step * 3, fb=0.35, wet=0.35)
    return z, out


def s_samplehold(root, rng):
    z = Z(root, loop_target=2.0)
    fr = freqs(z, vib_ct=0)
    vals = [rng.random() for _ in range(16)]
    step = z.loop_s / 16
    x = mix((saw(fr), 0.55), (pulse(fr, 0.25), 0.4), (pulse(fr, 0.5, mult=0.5), 0.15))
    x = ladder(x, lambda t: z.f0 * 1.3 + 200 + 9000 * vals[int(t / step) % 16] ** 2,
               lambda t: 3.25, drive=1.8, every=4)
    for i in range(z.n):
        t = i / SR
        u = t - int(t / step) * step
        x[i] *= 0.6 + 0.4 * math.exp(-u / 0.05)
    return z, amp_env(z, x, att=0.004, peak=1.0, sus=1.0)


def s_polymod(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=0)
    lr = z.rate(0.5)
    modsig = tri(fr, mult=3.0)
    scale = min(1.0, (330 / z.f0) ** 0.5)
    out = [0.0] * z.n
    ph = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        depth = scale * (0.25 + 1.1 * settle(t, 0.15) + 0.35 * (0.5 - 0.5 * math.cos(TAU * lr * t)))
        dt = f * (1 + depth * modsig[i]) / SR
        ph += dt
        ph -= math.floor(ph)
        out[i] = (2 * ph - 1) - polyblep(ph, abs(dt) or 1e-9)
    # cutoff poly-mod: the 3x triangle also sweeps the filter, sample by sample
    s1 = s2 = s3 = s4 = 0.0
    th = math.tanh
    res = []
    for i, v in enumerate(out):
        t = i / SR
        fc = (z.f0 * (2 + 8 * settle(t, 0.2)) + 900) * 2 ** (1.3 * modsig[i])
        g = 1 - math.exp(-TAU * min(fc, NYQ) / SR)
        xin = th(2.2 * v - 1.8 * s4)
        s1 += g * (xin - th(s1))
        s2 += g * (th(s1) - th(s2))
        s3 += g * (th(s2) - th(s3))
        s4 += g * (th(s3) - th(s4))
        res.append(s4)
    return z, amp_env(z, res, att=0.004, peak=1.2, sus=1.0, tau=0.2)


def s_phasedistort(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=10, delay=0.5)
    lr = z.rate(0.5)
    d = z.lock(0.6) / z.f0
    rmax = NYQ / z.f0
    out = [0.0] * z.n
    p1 = p2 = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        r = min(rmax, 1.5 + 9 * settle(t, 0.25) + 4 * (0.5 - 0.5 * math.cos(TAU * lr * t)))
        p1 += f / SR
        p1 -= math.floor(p1)
        p2 += f * (1 + d) / SR
        p2 -= math.floor(p2)
        a = (1 - p1) * (0.5 - 0.5 * math.cos(TAU * p1 * r))                 # saw window
        w2 = 1 - abs(2 * p2 - 1)                                            # triangle window
        b = w2 * (0.5 - 0.5 * math.cos(TAU * p2 * r * 0.75))
        out[i] = a + 0.7 * b
    out = lowpass1(out, 13000)
    return z, amp_env(z, out, att=0.004)


def s_vectorsynth(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=8, delay=0.6)
    A = mix((sine(fr), 0.8), (sine(fr, mult=2.0), 0.25))
    B = saw(fr)
    C = pulse(fr, 0.18)
    scale = min(1.0, (440 / z.f0) ** 0.5)
    D = []
    ph = mph = 0.0
    for f in fr:
        mph = (mph + 4 * f / SR) % 1.0
        ph = (ph + f / SR) % 1.0
        D.append(math.sin(TAU * ph + 2.2 * scale * math.sin(TAU * mph)))
    r = 1 / z.loop_s
    out = [0.0] * z.n
    for i in range(z.n):
        t = i / SR
        jx = math.cos(TAU * r * t) * ramp(t, 0.6)
        jy = math.sin(TAU * r * t) * ramp(t, 0.6)
        wa, wb = (1 - jx) * (1 - jy) / 4, (1 + jx) * (1 - jy) / 4
        wc, wd = (1 - jx) * (1 + jy) / 4, (1 + jx) * (1 + jy) / 4
        out[i] = A[i] * wa + 0.7 * B[i] * wb + 0.6 * C[i] * wc + D[i] * wd
    out = ensemble(z, out, wet=0.4)
    return z, amp_env(z, out, att=0.02)


def wave_frames():
    rng = random.Random(64)
    frames = []
    phases = [rng.random() * TAU for _ in range(48)]
    for k in range(32):
        c = 1.5 + k * 1.3
        fr = [0.0] * 128
        for h in range(1, 49):
            a = (1 / h) * (0.3 + 3 * math.exp(-((h - c) ** 2) / 6)) * (1.4 if (h + k) % 3 == 0 else 1.0)
            for j in range(128):
                fr[j] += a * math.sin(TAU * h * j / 128 + phases[h - 1])
        pk = max(abs(v) for v in fr) or 1
        frames.append([round(v / pk * 127) / 127 for v in fr])
    return frames


def s_digitalwave(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=6, delay=0.6)
    frames = wave_frames()
    lr = z.rate(0.5)
    out = [0.0] * z.n
    ph = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        pos = 31 * settle(t, 0.35) + (1 - settle(t, 0.35)) * (4 + 22 * (0.5 - 0.5 * math.cos(TAU * lr * t)))
        ph += f / SR
        ph -= math.floor(ph)
        out[i] = frames[min(31, int(pos))][int(ph * 128) & 127]
    out = lowpass1(out, min(15000, z.f0 * 64))
    return z, amp_env(z, out, att=0.003)


def s_fmmorph(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=9, delay=0.6)
    r1, r2, r3 = z.rate(0.5), z.rate(1.0), z.rate(0.25)
    d = z.lock(0.8) / z.f0
    scale = min(1.0, (440 / z.f0) ** 0.5)
    out = [0.0] * z.n
    p1 = p2 = p3 = q1 = 0.0
    fb = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        i3 = scale * (0.3 + 2.4 * (0.5 - 0.5 * math.cos(TAU * r1 * t)) + 2.5 * settle(t, 0.1))
        i2 = scale * (0.6 + 2.0 * (0.5 - 0.5 * math.cos(TAU * r2 * t + 1.3)))
        fbk = 0.2 + 0.7 * (0.5 - 0.5 * math.cos(TAU * r3 * t))
        p3 = (p3 + 3 * f / SR) % 1.0
        o3 = math.sin(TAU * p3 + fbk * fb)
        fb = o3
        p2 = (p2 + 2 * f / SR) % 1.0
        o2 = math.sin(TAU * p2 + i3 * o3)
        p1 = (p1 + f / SR) % 1.0
        q1 = (q1 + f * (1 + d) / SR) % 1.0
        out[i] = math.sin(TAU * p1 + i2 * o2) + 0.6 * math.sin(TAU * q1 + 0.6 * i2 * o2)
    return z, amp_env(z, out, att=0.004)


def s_jetstream(root, rng):
    z = Z(root, loop_target=4.0)
    fr = freqs(z, vib_ct=0)
    x = detuned(z, fr, [-7, 6], rng=rng)
    x = mix((x, 0.8), (saw(fr, mult=2.0), 0.2))
    r = 1 / z.loop_s
    n = z.n
    y = [0.0] * n
    d = 0.0
    for i in range(n):
        if i % 4 == 0:
            u = 0.5 - 0.5 * math.cos(TAU * r * i / SR)
            d = (0.15 + 7.5 * u * u) * SR / 1000
        rr = i - d
        fbv = 0.0
        if rr >= 1:
            a = int(rr)
            f = rr - a
            fbv = y[a] * (1 - f) + y[a + 1] * f if a + 1 < i else y[a]
        y[i] = x[i] + 0.78 * fbv
    out = [0.5 * (x[i] + y[i]) for i in range(n)]
    out = lowpass1(out, 11000)
    return z, amp_env(z, out, att=0.01)


SLICES = "nnsrnohnngsnrhot"


def s_glitchslicer(root, rng):
    z = Z(root, loop_target=2.0)
    n, L = z.n, z.loop
    fr = [z.f0] * n
    lr = z.rate(1.0)
    src = mix((saw(fr), 0.6), (pulse(fr, 0.3), 0.35), (sine(fr, mult=0.5), 0.15))
    src = ladder(src, lambda t: z.f0 * 3 + 1500 + 3500 * (0.5 - 0.5 * math.cos(TAU * lr * t)),
                 lambda t: 2.0, drive=1.8)
    base = src[n - L:n]         # the settled last loop, repeated: exactly periodic from the start
    src = [base[i % L] for i in range(n)]

    def at(i):
        return src[i % L]
    sl = L / 16
    fade = int(0.002 * SR)
    out = [0.0] * n
    for i in range(n):
        k = int((i % L) / sl)
        s0 = int(i // L * L + k * sl)
        j = i - s0
        ln = int(sl)
        op = SLICES[k]
        g = 1.0
        if op == "n":
            v = at(i)
        elif op == "r":
            v = at(s0 + ln - 1 - j)
        elif op == "s":
            v = at(s0 + j % max(1, ln // 4))
            g = 1.0 - 0.15 * (j // max(1, ln // 4))
        elif op == "o":
            v = at(s0 + 2 * j)
        elif op == "h":
            v = at(s0 + j // 2)
        elif op == "t":                       # tape stop: playback rate falling to 0
            u = j / ln
            v = at(s0 + int(ln * (u - 0.5 * u * u)))
            g = 1 - 0.5 * u
        else:                                 # gap
            v = at(i)
            g = 0.0 if j > fade * 6 else 1.0 - j / (fade * 6)
        jj = min(j, ln - 1 - j)
        if op == "s":
            q = max(1, ln // 4)
            jj = min(jj, j % q, q - 1 - j % q)
        out[i] = v * g * min(1.0, max(0, jj) / fade)
    return z, out


def s_noisetone(root, rng):
    z = Z(root)
    nz = periodic_noise(z, rng)
    for i in range(z.n):
        nz[i] *= 1 + 2.5 * settle(i / SR, 0.08)
    D = SR / z.f0 - 0.43
    a = 0.3
    fbk = 10 ** (-3 / (0.7 * z.f0))        # T60 ~0.7 s: settled well before the loop
    y = [0.0] * z.n
    lp = 0.0
    for i in range(z.n):
        r = i - D
        tap = 0.0
        if r >= 0:
            k = int(r)
            f = r - k
            tap = y[k] * (1 - f) + y[k + 1] * f if k + 1 < i else y[k]
        lp = (1 - a) * tap + a * lp
        y[i] = 0.08 * nz[i] + fbk * lp
    lr = z.rate(0.5)
    bp = svf_bp(y, lambda t: min(NYQ, z.f0 * (2 + 6 * (0.5 - 0.5 * math.cos(TAU * lr * t)))), 3.0)
    out = mix((y, 0.7), (bp, 0.9))
    return z, amp_env(z, out, att=0.02)


def s_harmonicbloom(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=8, delay=0.7)
    hmax = min(48, int(NYQ / (z.f0 * 1.01)))
    r1, r2 = z.rate(0.5), z.rate(0.25)
    out = [0.0] * z.n
    ph = 0.0
    amps = [0.0] * (hmax + 1)
    for i, f in enumerate(fr):
        t = i / SR
        if i % 64 == 0:
            c = 3 + 18 * (0.5 - 0.5 * math.cos(TAU * r1 * t))
            ev = 0.5 + 0.5 * math.cos(TAU * r2 * t)
            for h in range(1, hmax + 1):
                bloom = ramp(t - h * 0.012, 0.08)
                a = h ** -0.8 * (0.4 + 2.2 * math.exp(-((h - c) ** 2) / 10))
                amps[h] = a * bloom * (ev if h % 2 == 0 else 1.0)
        ph += f / SR
        ph -= math.floor(ph)
        s = 0.0
        w = TAU * ph
        for h in range(1, hmax + 1):
            s += amps[h] * math.sin(h * w)
        out[i] = s
    return z, amp_env(z, out, att=0.01, peak=1.0, sus=1.0)


def s_dualpeak(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=12, delay=0.5)
    x = mix((saw(fr), 0.7), (pulse(fr, 0.35), 0.4))
    lr = z.rate(0.5)
    lo, hi = max(1.0, 300 / z.f0), min(40.0, 0.35 * SR / z.f0)

    def h1(t):
        u = 0.5 - 0.5 * math.cos(TAU * lr * t)
        return z.f0 * lo * (hi / lo) ** u

    def h2(t):
        u = 0.5 + 0.5 * math.cos(TAU * lr * t)
        return z.f0 * lo * (hi / lo) ** (0.15 + 0.7 * u)
    a = svf_bp(x, h1, 14.0)
    b = svf_bp(x, h2, 11.0)
    out = drive(mix((a, 1.0), (b, 0.9), (lowpass1(x, z.f0 * 3), 0.6)), 2.0)
    return z, amp_env(z, out, att=0.005)


def s_tapechord(root, rng):
    ratios = [0.5, 1.0, 1.25, 1.5, 1.875]                  # just major seventh with the root below
    z = Z(root, base_ratio=1 / 8)
    wr, fl = z.rate(0.45), z.rate(6.5)
    fr = freqs(z, vib_ct=0, extra=lambda t: 0.09 * math.sin(TAU * wr * t) + 0.03 * math.sin(TAU * fl * t + 1))
    voices = []
    for k, r in enumerate(ratios):
        if z.f0 * r > 6000:
            continue
        voices.append((mix((saw(fr, mult=r, ph=rng.random()), 0.6), (pulse(fr, 0.4, mult=r), 0.3)),
                       0.9 if k == 0 else 0.6))
    x = mix(*voices)
    x = ladder(x, lambda t: 1800 + z.f0 * 3 + 2500 * settle(t, 0.3), lambda t: 0.4, drive=1.3)
    x = [math.tanh(1.8 * v) for v in x]
    x = lowpass1(x, 7000)
    h = svf_bp(periodic_noise(z, rng), lambda t: 5000, 0.7)
    x = [x[i] + 0.012 * h[i] for i in range(z.n)]
    return z, amp_env(z, x, att=0.04, peak=1.0, sus=1.0)


def s_chordstab(root, rng):
    z = Z(root, loop_target=None, length=2.5)
    semis = [0, 3, 7, 10, 14] if root < 84 else [-12, -9, -5, -2, 2]
    fr = [z.f0] * z.n
    voices = []
    for s in semis:
        for c in (-9, 8):
            voices.append((saw(fr, mult=2 ** ((s * 100 + c + rng.uniform(-2, 2)) / 1200), ph=rng.random()), 0.2))
    x = mix(*voices)
    x = ladder(x, lambda t: z.f0 * 1.5 + 400 + 9000 * math.exp(-t / 0.09), lambda t: 1.2, drive=1.8)
    for i in range(z.n):
        t = i / SR
        x[i] *= min(1.0, t / 0.002) * (0.75 * math.exp(-t / 0.22) + 0.25 * math.exp(-t / 0.6))
    x = fdn(x, mix=0.25, size=0.6, fb=0.72, damp=0.45)
    return z, x


def s_synthpluck(root, rng):
    z = Z(root, loop_target=None, length=3.5)
    fr = [z.f0] * z.n
    x = mix((saw(fr), 0.6), (pulse(fr, 0.5, mult=1.002), 0.45))
    x = ladder(x, lambda t: z.f0 * 1.2 + 250 + 7000 * math.exp(-t / 0.05), lambda t: 2.1, drive=1.8)
    for i in range(z.n):
        t = i / SR
        x[i] *= min(1.0, t / 0.001) * math.exp(-t / 0.28)
    x = echo(x, 0.375, fb=0.45, wet=0.45, damp_hz=2800)
    return z, x


SYNTHS = {
    "PolyBrass": s_polybrass, "StringMachine": s_stringmachine, "HyperSaw": s_hypersaw,
    "TranceGate": s_trancegate, "Wobble": s_wobble, "ArpMachine": s_arpmachine, "SampleHold": s_samplehold,
    "PolyMod": s_polymod, "PhaseDistort": s_phasedistort, "VectorSynth": s_vectorsynth,
    "DigitalWave": s_digitalwave, "FMMorph": s_fmmorph, "Jetstream": s_jetstream,
    "GlitchSlicer": s_glitchslicer, "NoiseTone": s_noisetone, "HarmonicBloom": s_harmonicbloom,
    "DualPeak": s_dualpeak, "TapeChord": s_tapechord, "ChordStab": s_chordstab, "SynthPluck": s_synthpluck,
}
DESC = {}
for _ln in __doc__.splitlines():
    _p = _ln.split(None, 1)
    if _ln.startswith("  ") and len(_p) == 2 and _p[0] in SYNTHS:
        DESC[_p[0]] = _p[1].strip()


def finish(z, x):
    x = dc_block(x)
    if z.loop:
        seg = x[z.start:]
    else:
        seg = x[:int(0.4 * SR)]
    rms = math.sqrt(sum(v * v for v in seg) / len(seg)) or 1.0
    pk = max(abs(v) for v in x) or 1.0
    g = min(0.2 / rms, 0.9 / pk)
    fi = int(0.003 * SR)
    x = [v * g * min(i / fi, 1.0) for i, v in enumerate(x)]
    if z.loop:
        x = bake(z, x)
    else:
        fo = int(0.3 * SR)
        n = len(x)
        for k in range(n - fo, n):
            u = (n - k) / fo
            x[k] *= u * u
    pk = max(abs(v) for v in x)
    if pk > 0.9:
        x = [v * 0.9 / pk for v in x]
    return x


def render_zone(job):
    name, idx, root, out_dir = job
    rng = random.Random(seed_for(name, root))
    z, x = SYNTHS[name](root, rng)
    x = finish(z, x[:z.n])
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), z.start


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Synth"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(SYNTHS)
    for nme in names:
        if nme not in SYNTHS:
            raise SystemExit(f"unknown synth '{nme}' (have: {', '.join(SYNTHS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(ROOTS, start=1)]
    jobs.sort(key=lambda j: j[2])          # high (cheap) and low zones interleave less badly
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs, chunksize=1)

    for nme in names:
        oneshot = next(r for r in results if r[0] == nme)[5] is None
        head = ("// One-shot: rings out. Suggested amp envelope: attack 0, sustain full, release ~0.3 s."
                if oneshot else
                "// Attack baked in, seamless sustain loop. Suggested amp envelope: attack 0, sustain full, "
                "release ~0.3 s.")
        lines = [f"// {nme}: {DESC.get(nme, '')}. Generated by tools/gen_synths.py.", head, "", "<group>"]
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - 3
            hi = 127 if idx == len(ROOTS) else root + 2
            reg = (f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} offset=0 "
                   f"end={length - 1} ")
            reg += ("loop_mode=one_shot" if ls is None else
                    f"loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}")
            lines.append(reg)
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
