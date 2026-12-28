#!/usr/bin/env python3
"""Generate lead multisamples in presets/Multisamples/Lead (stdlib only, deterministic).

Twenty leads, each built a different way, all with a baked attack (pitch scoops, filter / fold / index
envelopes, delayed vibrato) followed by a sustain loop:

  SyncScream    hard-sync saw, slave ratio swept by a loop-locked LFO, driven
  SuperSaw      seven detuned saws, bright filter, wide chorus
  ChipArp       pulse lead cycling 12.5 / 25 / 50 % widths in a chip-style rhythm, octave blips
  AcidLead      saw into a screaming resonant ladder with a wobbling cutoff
  FMScreamer    two-operator FM with operator feedback and a breathing index
  FoldLead      west-coast wavefolded triangle, fold depth on an LFO
  PWMLead       classic pulse-width-modulated pulse pair through a warm ladder
  TalkBox       saw through three formants walking a > e > i > o > u
  RingLead      saw ring-modulated by a sine a fifth above the octave: metallic, still in tune
  Etherwave     near-sine with wide slow vibrato and a gliding scoop, theremin-like
  Whistle       pure sine, breath noise through a band at the note, flutter
  BitCrusher    saw / square mix decimated and quantised, crush depth breathing
  FuzzGuitar    saw + pulse through fuzz and a cabinet, feedback octave swelling in
  RaveHoover    detuned PWM saws with a dive-bomb attack and heavy chorus
  BowedLead     bowed-string lead: saw with violin body formants, bow noise, expressive vibrato
  ReedSax       reed lead: shaped square through sax formants, breath, light growl
  FatTriple     three oscillators (saw, saw, square an octave down) into a ladder with glide
  ShimmerLead   saw + octave sine into a loop-locked feedback delay, airy
  ZapLead       FM with a stepped modulator ratio cycling a laser-like timbre
  VocoderLead   robot voice: harmonics weighted by a moving vowel envelope, buzzy

Loop: a whole number of periods of the note (~2 s) after a 1 s attack; vibrato and every LFO run at
multiples of 1 / loop length and envelopes are settled before the loop, with a 0.1 s crossfade baked
into the end of the loop for what is left (filters, noise, delays). 13 zones rooted every 6
semitones (MIDI 24..96, covering keys 0..127), 48 kHz 24-bit mono FLAC.

Usage: python3 tools/gen_leads.py [--out DIR] [Name ...]   (default: all leads)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_basses import ladder  # noqa: E402
from gen_pads import SR, TAU, chorus, dc_block, level, midi_hz, polyblep, seed_for, write_flac  # noqa: E402

ATK = 1.0
LOOP_TARGET = 2.0
XFADE = 0.1
ROOTS = list(range(24, 97, 6))


class Z:
    """Zone timing: f0 snapped so the loop is whole periods of fbase = f0 * base_ratio."""

    def __init__(self, root, base_ratio=1.0):
        fb = midi_hz(root) * base_ratio
        cycles = max(2, round(LOOP_TARGET * fb))
        self.loop = round(cycles * SR / fb)
        self.f0 = cycles * SR / self.loop / base_ratio
        self.start = int(ATK * SR)
        self.n = self.start + self.loop
        self.loop_s = self.loop / SR
        self.root = root

    def rate(self, hz):
        """Nearest loop-safe LFO rate to hz."""
        return max(1, round(hz * self.loop_s)) / self.loop_s


def ramp(t, ta):
    if t <= 0:
        return 0.0
    if t >= ta:
        return 1.0
    return 0.5 - 0.5 * math.cos(math.pi * t / ta)


def settle(t, tau):
    """exp(-t / tau) bent to reach 0 exactly at ATK."""
    if t >= ATK:
        return 0.0
    z = math.exp(-ATK / tau)
    return (math.exp(-t / tau) - z) / (1 - z)


def freqs(z, vib_ct=18, vib_hz=5.5, delay=0.3, scoop_st=0.0, scoop_s=0.06, extra=None):
    """Per-sample frequency: scoop into the note, delayed vibrato (loop-locked), optional extra(t) in st."""
    r = z.rate(vib_hz)
    out = [0.0] * z.n
    for i in range(z.n):
        t = i / SR
        st = vib_ct / 100 * ramp(t - delay, 0.45) * math.sin(TAU * r * t)
        if scoop_st:
            st += scoop_st * settle(t, scoop_s) if scoop_s < ATK / 4 else 0.0
        if extra:
            st += extra(t)
        out[i] = z.f0 * 2 ** (st / 12)
    return out


def saw(fr, mult=1.0, ph=0.0):
    out = [0.0] * len(fr)
    for i, f in enumerate(fr):
        dt = f * mult / SR
        ph += dt
        if ph >= 1.0:
            ph -= 1.0
        out[i] = (2 * ph - 1) - polyblep(ph, dt)
    return out


def pulse(fr, pw, mult=1.0, ph=0.0):
    """pw: float or per-sample list."""
    out = [0.0] * len(fr)
    const = not isinstance(pw, list)
    for i, f in enumerate(fr):
        dt = f * mult / SR
        ph += dt
        if ph >= 1.0:
            ph -= 1.0
        w = pw if const else pw[i]
        p2 = ph + 1 - w
        if p2 >= 1.0:
            p2 -= 1.0
        out[i] = ((2 * ph - 1) - polyblep(ph, dt)) - ((2 * p2 - 1) - polyblep(p2, dt))
    return out


def sine(fr, mult=1.0, ph=0.0):
    out = [0.0] * len(fr)
    for i, f in enumerate(fr):
        ph += f * mult / SR
        if ph >= 1.0:
            ph -= 1.0
        out[i] = math.sin(TAU * ph)
    return out


def tri(fr, mult=1.0, ph=0.0):
    out = [0.0] * len(fr)
    for i, f in enumerate(fr):
        ph += f * mult / SR
        if ph >= 1.0:
            ph -= 1.0
        out[i] = 4 * abs(ph - 0.5) - 1
    return out


def mix(*pairs):
    n = len(pairs[0][0])
    out = [0.0] * n
    for x, g in pairs:
        for i in range(n):
            out[i] += x[i] * g
    return out


def svf_bp(x, fc_fn, q, every=16):
    """State-variable bandpass, fc_fn(t) in Hz."""
    out = [0.0] * len(x)
    lp = bp = 0.0
    g = 0.0
    k = 1 / q
    for i, v in enumerate(x):
        if i % every == 0:
            g = 2 * math.sin(math.pi * min(fc_fn(i / SR), 0.2 * SR) / SR)
        hp = v - lp - k * bp
        bp += g * hp
        lp += g * bp
        out[i] = bp
    return out


def formants(x, vowel_fn, q=8.0):
    """vowel_fn(t) -> [(f1, g1), (f2, g2), (f3, g3)]; three parallel bandpasses."""
    out = [0.0] * len(x)
    for j in range(3):
        y = svf_bp(x, lambda t, j=j: vowel_fn(t)[j][0], q)
        gains = [vowel_fn(i / SR)[j][1] for i in range(0, len(x), 64)]
        for i in range(len(x)):
            out[i] += y[i] * gains[i >> 6]
    return out


VOWELS = {"a": [(800, 1.0), (1150, 0.6), (2900, 0.25)], "e": [(400, 1.0), (1700, 0.45), (2600, 0.3)],
          "i": [(300, 1.0), (2200, 0.35), (3000, 0.3)], "o": [(450, 1.0), (800, 0.7), (2830, 0.15)],
          "u": [(330, 1.0), (700, 0.4), (2700, 0.1)]}


def vowel_walk(seq, period):
    """Smooth walk through vowels, one lap per period seconds."""
    m = len(seq)

    def fn(t):
        u = (t / period) % 1.0 * m
        a, b = VOWELS[seq[int(u) % m]], VOWELS[seq[(int(u) + 1) % m]]
        w = u - int(u)
        w = w * w * (3 - 2 * w)
        return [(a[k][0] * (1 - w) + b[k][0] * w, a[k][1] * (1 - w) + b[k][1] * w) for k in range(3)]
    return fn


def lowpass1(x, hz):
    a = 1 - math.exp(-TAU * hz / SR)
    y = 0.0
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        y += a * (v - y)
        out[i] = y
    return out


def noise(n, rng):
    return [rng.uniform(-1, 1) for _ in range(n)]


def amp_env(z, x, att=0.008, peak=1.0, sus=0.85, tau=0.25):
    for i in range(z.n):
        t = i / SR
        x[i] *= ramp(t, att) * (sus + (peak - sus) * settle(t, tau))
    return x


def drive(x, k):
    return [math.tanh(k * v) for v in x]


# ---------------------------------------------------------------- the leads

def l_syncscream(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=20, scoop_st=-2)
    lr = z.rate(0.5)
    out = [0.0] * z.n
    mph = sph = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        ratio = 1.6 + 2.4 * settle(t, 0.2) + 1.1 * (0.5 - 0.5 * math.cos(TAU * lr * t))
        mph += f / SR
        sdt = f * ratio / SR
        sph += sdt
        if mph >= 1.0:
            mph -= 1.0
            sph = mph * ratio
        if sph >= 1.0:
            sph -= math.floor(sph)
        out[i] = 2 * sph - 1
    out = lowpass1(out, min(12000, z.f0 * 40))
    return z, amp_env(z, drive(out, 1.8))


def l_supersaw(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=10, delay=0.5)
    cents = [-22, -14, -6, 0, 7, 15, 23]
    voices = [saw([f * 2 ** (c / 1200) for f in fr], ph=rng.random()) for c in cents]
    x = mix(*[(v, 1 / 7) for v in voices])
    x = ladder(x, lambda t: z.f0 * (6 + 30 * settle(t, 0.15)) + 3000, lambda t: 0.4, drive=1.2)
    x = chorus(x, mix=0.4)
    return z, amp_env(z, x)


def l_chiparp(root, rng):
    z = Z(root)
    step = z.loop_s / 32                     # 32 blips per loop
    octs = [0, 0, 12, 0, 0, 12, 7, 12]

    def extra(t):
        return octs[int(t / step) % len(octs)] if t > 0.15 else 0.0
    fr = freqs(z, vib_ct=8, vib_hz=6.0, delay=0.5, extra=extra)
    widths = [0.125, 0.25, 0.5, 0.25]
    pw = [widths[int(i / SR / (step * 2)) % 4] for i in range(z.n)]
    x = pulse(fr, pw)
    x = [round(v * 7) / 7 for v in x]
    return z, amp_env(z, x, att=0.002, sus=0.8, tau=0.1)


def l_acidlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=12, scoop_st=-1)
    lr = z.rate(1.5)
    x = saw(fr)
    x = ladder(x, lambda t: z.f0 * (2.5 + 10 * settle(t, 0.1) + 4 * (0.5 + 0.5 * math.sin(TAU * lr * t))),
               lambda t: 3.3, drive=2.4)
    return z, amp_env(z, drive(x, 1.5))


def l_fmscreamer(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=22, scoop_st=-3, scoop_s=0.05)
    lr = z.rate(0.75)
    scale = min(1.0, (440 / z.f0) ** 0.5)
    out = [0.0] * z.n
    cph = mph = 0.0
    fb = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        idx = scale * (1.5 + 3.5 * settle(t, 0.12) + 1.2 * (0.5 - 0.5 * math.cos(TAU * lr * t)))
        mph = (mph + f / SR) % 1.0
        m = math.sin(TAU * mph + 0.9 * fb)
        fb = m
        cph = (cph + f / SR) % 1.0
        out[i] = math.sin(TAU * cph + idx * m)
    return z, amp_env(z, out)


def l_foldlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=15)
    lr = z.rate(0.5)
    x = tri(fr)
    out = [0.0] * z.n
    for i, v in enumerate(x):
        t = i / SR
        g = 1.2 + 3.0 * settle(t, 0.2) + 1.6 * (0.5 - 0.5 * math.cos(TAU * lr * t))
        out[i] = math.sin(math.pi / 2 * g * v)
    out = lowpass1(out, min(14000, z.f0 * 30))
    return z, amp_env(z, out)


def l_pwmlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=14)
    r1, r2 = z.rate(0.7), z.rate(1.1)
    pw1 = [0.5 + 0.38 * math.sin(TAU * r1 * i / SR) for i in range(z.n)]
    pw2 = [0.5 + 0.38 * math.sin(TAU * r2 * i / SR + 1.0) for i in range(z.n)]
    d = z.rate(0.6) / z.f0
    x = mix((pulse(fr, pw1), 0.5), (pulse(fr, pw2, mult=1 + d), 0.5))
    x = ladder(x, lambda t: z.f0 * (4 + 12 * settle(t, 0.25)) + 1200, lambda t: 0.8, drive=1.4)
    return z, amp_env(z, x)


def l_talkbox(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=10, delay=0.6)
    src = mix((saw(fr), 0.8), (pulse(fr, 0.3), 0.3))
    x = formants(src, vowel_walk("aeiou", z.loop_s / 2), q=9.0)
    return z, amp_env(z, drive(x, 1.6))


def l_ringlead(root, rng):
    z = Z(root, base_ratio=0.5)           # loop on whole periods of f0/2 so the 3 f0 / 2 ring repeats
    fr = freqs(z, vib_ct=12)
    c = saw(fr)
    m = sine(fr, mult=2.5)
    x = [c[i] * (0.35 + 0.65 * m[i]) for i in range(z.n)]
    x = lowpass1(x, min(14000, z.f0 * 24))
    return z, amp_env(z, x)


def l_etherwave(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=45, vib_hz=5.0, delay=0.15, scoop_st=-5, scoop_s=0.12)
    s = sine(fr)
    x = [v + 0.12 * v * v * v + 0.05 * v * v for v in s]
    return z, amp_env(z, x, att=0.06, peak=0.9, sus=1.0, tau=0.3)


def l_whistle(root, rng):
    z = Z(root)
    fl = z.rate(11.0)
    fr = freqs(z, vib_ct=12, vib_hz=5.0, delay=0.25, scoop_st=-1.5, scoop_s=0.05,
               extra=lambda t: 0.04 * math.sin(TAU * fl * t))
    s = sine(fr)
    air = svf_bp(noise(z.n, rng), lambda t: z.f0 * 1.02, 6.0)
    pk = max(abs(v) for v in air) or 1
    x = [s[i] + 0.12 * air[i] / pk for i in range(z.n)]
    return z, amp_env(z, x, att=0.03, peak=1.0, sus=0.9, tau=0.3)


def l_bitcrusher(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=16)
    x = mix((saw(fr), 0.6), (pulse(fr, 0.5, mult=0.5), 0.4))
    lr = z.rate(0.5)
    out = [0.0] * z.n
    hold = 0.0
    cnt = 0
    for i, v in enumerate(x):
        t = i / SR
        crush = 0.5 - 0.5 * math.cos(TAU * lr * t)
        step = 1 + int(2 + 10 * crush)
        if cnt <= 0:
            hold = v
            cnt = step
        cnt -= 1
        levels = 4 + 28 * (1 - crush)
        out[i] = round(hold * levels) / levels
    return z, amp_env(z, out)


def l_fuzzguitar(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=28, vib_hz=5.0, delay=0.5, scoop_st=-2, scoop_s=0.04)
    x = mix((saw(fr), 0.7), (pulse(fr, 0.4), 0.3))
    x = [math.tanh(9 * v) for v in lowpass1(x, 3000)]
    fbk = sine(fr, mult=2.0)                           # feedback octave blooming in
    x = [x[i] + 0.5 * ramp(i / SR - 0.2, 0.7) * fbk[i] for i in range(z.n)]
    x = drive(x, 1.5)
    x = lowpass1(lowpass1(x, 4200), 5200)              # cabinet
    x = svf_bp(x, lambda t: 1800, 0.9)
    return z, amp_env(z, x, att=0.004, peak=1.3, sus=1.0, tau=0.12)


def l_ravehoover(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=8, delay=0.4, extra=lambda t: -12 * settle(t, 0.09) if t < 0.5 else 0.0)
    r = z.rate(0.9)
    pw = [0.5 + 0.35 * math.sin(TAU * r * i / SR) for i in range(z.n)]
    x = mix((saw(fr), 0.4), (saw(fr, mult=2 ** (-12.2 / 12)), 0.3), (saw(fr, mult=2 ** (0.18 / 12)), 0.3),
            (pulse(fr, pw, mult=0.5), 0.35))
    x = chorus(chorus(x, mix=0.5, base_ms=9, depth_ms=6), mix=0.5, base_ms=17, depth_ms=8)
    x = ladder(x, lambda t: 2500 + z.f0 * 6, lambda t: 0.3, drive=1.4)
    return z, amp_env(z, x)


def l_bowedlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=30, vib_hz=5.8, delay=0.2, scoop_st=-0.6, scoop_s=0.05)
    x = saw(fr)
    body = [(280, 1.0, 4), (480, 0.8, 5), (1100, 0.5, 4), (2500, 0.6, 3), (3500, 0.3, 4)]
    out = [0.0] * z.n
    for fc, g, q in body:
        y = svf_bp(x, lambda t, fc=fc: fc, q)
        for i in range(z.n):
            out[i] += y[i] * g
    bow = svf_bp(noise(z.n, rng), lambda t: 3000, 1.0)
    pk = max(abs(v) for v in out) or 1
    out = [out[i] / pk + 0.05 * bow[i] * (1 + 2 * settle(i / SR, 0.08)) for i in range(z.n)]
    return z, amp_env(z, out, att=0.09, peak=1.15, sus=1.0, tau=0.2)


def l_reedsax(root, rng):
    z = Z(root)
    gr = z.rate(28.0)
    fr = freqs(z, vib_ct=20, vib_hz=5.2, delay=0.35, scoop_st=-1.2, scoop_s=0.05)
    x = pulse(fr, 0.42)
    x = [math.tanh(2.5 * v) for v in lowpass1(x, min(6000, z.f0 * 10))]
    x = [x[i] * (1 + 0.15 * math.sin(TAU * gr * i / SR)) for i in range(z.n)]   # growl
    sax = [(550, 1.0, 5), (1500, 0.6, 5), (2500, 0.3, 5)]
    out = [0.0] * z.n
    for fc, g, q in sax:
        y = svf_bp(x, lambda t, fc=fc: fc, q)
        for i in range(z.n):
            out[i] += y[i] * g
    out = mix((out, 1.0), (x, 0.25))
    br = svf_bp(noise(z.n, rng), lambda t: 2200, 1.5)
    pk = max(abs(v) for v in out) or 1
    out = [out[i] / pk + 0.06 * br[i] for i in range(z.n)]
    return z, amp_env(z, out, att=0.03, peak=1.2, sus=1.0, tau=0.1)


def l_fattriple(root, rng):
    z = Z(root, base_ratio=0.5)
    fr = freqs(z, vib_ct=10, delay=0.6, scoop_st=-7, scoop_s=0.07)
    d = z.rate(0.8) / z.f0
    x = mix((saw(fr), 0.4), (saw(fr, mult=1 + d), 0.35), (pulse(fr, 0.5, mult=0.5), 0.35))
    x = ladder(x, lambda t: z.f0 * (3 + 14 * settle(t, 0.3)) + 600, lambda t: 1.6, drive=2.0)
    return z, amp_env(z, x)


def l_shimmerlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=12, delay=0.4)
    x = mix((saw(fr), 0.6), (sine(fr, mult=2.0), 0.4))
    x = ladder(x, lambda t: z.f0 * 5 + 2500, lambda t: 0.2, drive=1.1)
    dl = z.loop // 8                       # delay locked to the loop
    out = x[:]
    for i in range(dl, z.n):
        out[i] += 0.55 * out[i - dl] * 0.8
    out = chorus(out, mix=0.35)
    return z, amp_env(z, out)


def l_zaplead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=10, delay=0.5)
    step = z.loop_s / 16
    ratios = [1, 2, 3, 0.5, 4, 1.5, 2, 5]   # integer / half ratios: spectra stay on the note's harmonics
    scale = min(1.0, (440 / z.f0) ** 0.5)
    out = [0.0] * z.n
    cph = mph = 0.0
    for i, f in enumerate(fr):
        t = i / SR
        k = int(t / step)
        rr = ratios[k % len(ratios)]
        mph = (mph + f * rr / SR) % 2.0
        cph = (cph + f / SR) % 1.0
        ph_in = (t - k * step) / step
        idx = scale * (0.6 + 3.5 * math.exp(-ph_in * 4))
        out[i] = math.sin(TAU * cph + idx * math.sin(TAU * mph))
    return z, amp_env(z, out, att=0.003)


def l_vocoderlead(root, rng):
    z = Z(root)
    fr = freqs(z, vib_ct=4, delay=0.8)
    src = mix((saw(fr), 0.7), (pulse(fr, 0.5), 0.3))
    x = formants(src, vowel_walk("aoeia", z.loop_s), q=14.0)
    x = [math.tanh(2.0 * v) for v in x]
    x = mix((x, 1.0), (svf_bp(src, lambda t: 6000, 2.0), 0.15))   # buzz on top
    return z, amp_env(z, x)


LEADS = {
    "SyncScream": l_syncscream, "SuperSaw": l_supersaw, "ChipArp": l_chiparp, "AcidLead": l_acidlead,
    "FMScreamer": l_fmscreamer, "FoldLead": l_foldlead, "PWMLead": l_pwmlead, "TalkBox": l_talkbox,
    "RingLead": l_ringlead, "Etherwave": l_etherwave, "Whistle": l_whistle, "BitCrusher": l_bitcrusher,
    "FuzzGuitar": l_fuzzguitar, "RaveHoover": l_ravehoover, "BowedLead": l_bowedlead, "ReedSax": l_reedsax,
    "FatTriple": l_fattriple, "ShimmerLead": l_shimmerlead, "ZapLead": l_zaplead,
    "VocoderLead": l_vocoderlead,
}
DESC = {k: line.split(None, 1)[1].strip() for k, line in
        ((ln.split()[0], ln) for ln in __doc__.splitlines() if ln.startswith("  ") and ln.split()
         and ln.split()[0] in ("SyncScream", "SuperSaw", "ChipArp", "AcidLead", "FMScreamer", "FoldLead",
                               "PWMLead", "TalkBox", "RingLead", "Etherwave", "Whistle", "BitCrusher",
                               "FuzzGuitar", "RaveHoover", "BowedLead", "ReedSax", "FatTriple",
                               "ShimmerLead", "ZapLead", "VocoderLead"))}


def bake(z, x):
    """Crossfade the end of the loop into the stretch one loop earlier: seamless by construction."""
    X = int(XFADE * SR)
    le, L = z.n, z.loop
    src = x[:]
    for i in range(le - X, le):
        u = (i - (le - X)) / X
        x[i] = src[i] * math.cos(u * math.pi / 2) + src[i - L] * math.sin(u * math.pi / 2)
    return x


def render_zone(job):
    name, idx, root, out_dir = job
    rng = random.Random(seed_for(name, root))
    z, x = LEADS[name](root, rng)
    x = level(dc_block(x[:z.n]), target_rms=0.2)
    x = bake(z, x)
    pk = max(abs(v) for v in x)
    if pk > 0.9:
        x = [v * 0.9 / pk for v in x]
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), z.start


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Lead"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(LEADS)
    for nme in names:
        if nme not in LEADS:
            raise SystemExit(f"unknown lead '{nme}' (have: {', '.join(LEADS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(ROOTS, start=1)]
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs)

    for nme in names:
        lines = [f"// {nme}: {DESC.get(nme, '')}. Generated by tools/gen_leads.py.",
                 "// Attack baked in, seamless sustain loop. Suggested amp envelope: attack 0, sustain full, "
                 "release ~0.2 s.", "", "<group>"]
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - 3
            hi = 127 if idx == len(ROOTS) else root + 2
            lines.append(f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} offset=0 "
                         f"end={length - 1} loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}")
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
