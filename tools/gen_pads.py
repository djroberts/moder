#!/usr/bin/env python3
"""Generate the original pad multisamples in presets/Multisamples/Pads (stdlib only, deterministic).

Each pad: 13 zones rooted every 6 semitones (MIDI 24..96, covering 0..127), 10 s per zone,
48 kHz 24-bit mono FLAC (the engine downmixes stereo anyway), plus <Name>.sfz.
The loop runs 2..10 s with a 1.5 s equal-power crossfade baked into the audio; slow
movement is built from cycles that divide the 8 s loop, so the loop is seamless.
Amp envelopes belong in the preset (the SFZ loader ignores ampeg_*).

Pads (each a different synthesis idea):
  SlowTide      detuned band-limited saws + drifting pulse through a slowly swaying lowpass
  VowelChoir    buzzy source through three formant filters gliding a > o > u > e
  BowedMetal    inharmonic partials of a bowed plate, slow beating twins, bow noise
  SpectralScan  additive harmonics with two spectral peaks sweeping up and down the series
  Ascension     Shepard-style octave/fifth stack whose brightness rises forever, in tune
  WornTape      soft drawbar tones through tape wow/flutter, saturation, hiss
  Starfield     granular cloud of short harmonic sine grains over a faint bed
  Vapor         two FM pairs (one with a 1.5 ratio) and slowly breathing indices
  WindHarp      noise blown through tuned feedback combs: an aeolian string
  Cathedral     detuned organ ranks in a small diffuse reverb
  PixelHaze     detuned squares, sample-and-hold rate sweep and 6-bit quantize

Usage: python3 tools/gen_pads.py [--out DIR] [Name ...]   (default: all pads)
"""
import math
import multiprocessing
import random
import shutil
import struct
import subprocess
import sys
import wave
import zlib
from pathlib import Path

SR = 48000
TAU = 2 * math.pi
LENGTH = 10.0
LOOP_START = 2.0
LOOP_END = LENGTH
LOOP_LEN = LOOP_END - LOOP_START
XFADE = 1.5
TOTAL = int(LENGTH * SR)
NYQ_SAFE = 0.42 * SR
ROOTS = list(range(24, 97, 6))  # 13 zones


def midi_hz(m):
    return 440.0 * 2 ** ((m - 69) / 12)


def polyblep(t, dt):
    if t < dt:
        t /= dt
        return t + t - t * t - 1.0
    if t > 1.0 - dt:
        t = (t - 1.0) / dt
        return t * t + t + t + 1.0
    return 0.0


def seed_for(name, root):
    return zlib.crc32(f"{name}:{root}".encode())


# ================================================================== pads

def r_slowtide(root):
    rng = random.Random(root * 7919)
    f0 = midi_hz(root)
    saws = []
    for cents in (-14.0, -6.0, 0.0, 7.0, 13.0):
        saws.append({
            "ph": rng.random(),
            "ratio": 2 ** (cents / 1200),
            "drift_rate": rng.choice((1, 2, 3)) / LOOP_LEN,
            "drift_ph": rng.random() * TAU,
            "drift_ct": 2.5 + rng.random() * 2.0,
        })
    pulse_ph, pulse_ph2 = rng.random(), rng.random()
    pwm_rate = 1 / LOOP_LEN * 2
    base_cut = min(max(f0 * 2.2, 180.0), 4200.0)
    peak_cut = min(max(f0 * 9.0, 900.0), 9000.0)
    air_f = min(max(f0 * 12, 3000.0), 9000.0)
    w = TAU * air_f / SR
    al = math.sin(w) / (2 * 1.2)
    a0 = 1 + al
    ab0, ab2 = al / a0, -al / a0
    aa1, aa2 = -2 * math.cos(w) / a0, (1 - al) / a0
    ax1 = ax2 = ay1 = ay2 = 0.0
    sub_gain = 0.35 if root < 60 else (0.15 if root < 72 else 0.0)
    low = band = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        s = 0.0
        for o in saws:
            drift = o["drift_ct"] * math.sin(TAU * o["drift_rate"] * t + o["drift_ph"])
            f = f0 * o["ratio"] * 2 ** (drift / 1200)
            dt = f / SR
            o["ph"] += dt
            if o["ph"] >= 1.0:
                o["ph"] -= 1.0
            s += (2.0 * o["ph"] - 1.0) - polyblep(o["ph"], dt)
        s *= 0.2
        pf = f0 * 0.5 * 2 ** (3.0 * math.sin(TAU * t / LOOP_LEN) / 1200)
        dt = pf / SR
        width = 0.5 + 0.35 * math.sin(TAU * pwm_rate * t)
        pulse_ph = (pulse_ph + dt) % 1.0
        pulse_ph2 = (pulse_ph + width) % 1.0
        sa = (2 * pulse_ph - 1) - polyblep(pulse_ph, dt)
        sb = (2 * pulse_ph2 - 1) - polyblep(pulse_ph2, dt)
        s += 0.22 * (sa - sb) * 0.5
        if sub_gain:
            s += sub_gain * math.sin(TAU * f0 * 0.5 * t)
        opening = min(t / 2.5, 1.0)
        opening = opening * opening * (3 - 2 * opening)
        sway = 0.5 + 0.35 * math.sin(TAU * t / LOOP_LEN) + 0.15 * math.sin(TAU * 2 * t / LOOP_LEN + 1.3)
        cut = base_cut + (peak_cut - base_cut) * opening * (0.35 + 0.65 * sway) * 0.7
        g = 2 * math.sin(math.pi * min(cut, SR * 0.2) / SR)
        high = s - low - 0.55 * band
        band += g * high
        low += g * band
        nz = rng.uniform(-1.0, 1.0)
        ay = ab0 * nz + ab2 * ax2 - aa1 * ay1 - aa2 * ay2
        ax2, ax1, ay2, ay1 = ax1, nz, ay1, ay
        air = ay * (0.5 + 0.5 * math.sin(TAU * 0.5 * t / LOOP_LEN * 2 - 1.0)) * 0.06
        breath = 0.85 + 0.15 * math.sin(TAU * t / LOOP_LEN + 0.4)
        out[i] = (low + air) * breath
    return out


def r_vowelchoir(root):
    rng = random.Random(seed_for("VowelChoir", root))
    f0 = midi_hz(root)
    sin = math.sin
    vowels = [(800, 1150, 2900), (450, 800, 2830), (325, 700, 2530), (400, 1700, 2600)]
    gains = (1.0, 0.55, 0.3)
    voices = [[rng.random(), 2 ** (c / 1200), rng.random() * TAU] for c in (-9.0, 0.0, 8.0)]
    lp, bp = [0.0] * 3, [0.0] * 3
    fc, qd = [0.0] * 3, [0.0] * 3
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 32 == 0:
            pos = (t / LOOP_LEN * 4) % 4          # four vowels per loop
            a = int(pos)
            fr = pos - a
            fr = fr * fr * (3 - 2 * fr)
            v0, v1 = vowels[a], vowels[(a + 1) % 4]
            for k in range(3):
                F = v0[k] + (v1[k] - v0[k]) * fr
                fc[k] = 2 * sin(math.pi * F / SR)
                qd[k] = (60 + F * 0.07) / F
        s = 0.0
        for v in voices:
            f = f0 * v[1] * (1 + 0.004 * sin(TAU * 5.0 * t + v[2]))   # 5 Hz vibrato: 40 cycles per loop
            dt = f / SR
            v[0] += dt
            if v[0] >= 1.0:
                v[0] -= 1.0
            s += (2 * v[0] - 1) - polyblep(v[0], dt)
        s = s * 0.33 + rng.uniform(-0.03, 0.03)
        y = 0.0
        for k in range(3):
            hp = s - lp[k] - qd[k] * bp[k]
            bp[k] += fc[k] * hp
            lp[k] += fc[k] * bp[k]
            y += gains[k] * bp[k] * qd[k]
        out[i] = y
    return out


def r_bowedmetal(root):
    rng = random.Random(seed_for("BowedMetal", root))
    f0 = midi_hz(root)
    sin = math.sin
    ratios = [1.0, 2.02, 2.76, 3.98, 5.40, 6.83, 8.12, 9.71, 11.4]
    parts = []
    for k, r in enumerate(ratios):
        f = f0 * r
        if f > NYQ_SAFE:
            break
        for tw, g in ((0.0, 1.0), (1 / LOOP_LEN, 0.6)):   # twin beats once per loop
            parts.append([TAU * (f + tw) / SR, rng.random() * TAU, g / (k + 1) ** 0.8,
                          TAU * rng.choice((1, 2, 3)) / LOOP_LEN, rng.random() * TAU, 0.0])
    lp1 = lp2 = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 64 == 0:
            for p in parts:
                p[5] = p[2] * (0.55 + 0.45 * sin(p[3] * t + p[4]))
        s = 0.0
        for p in parts:
            s += p[5] * sin(p[0] * i + p[1])
        nz = rng.uniform(-1, 1)
        lp1 += 0.08 * (nz - lp1)
        lp2 += 0.01 * (nz - lp2)
        bow = (lp1 - lp2) * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN)) * 0.25
        out[i] = s + bow
    return out


def r_spectralscan(root):
    rng = random.Random(seed_for("SpectralScan", root))
    f0 = midi_hz(root)
    sin, cos, exp = math.sin, math.cos, math.exp
    K = max(1, min(24, int(NYQ_SAFE / f0)))
    amps = [0.0] * K
    ph = rng.random() * TAU
    out = [0.0] * TOTAL
    span = min(K, 16) - 1
    for i in range(TOTAL):
        t = i / SR
        if i % 64 == 0:
            c1 = 1 + span * (0.5 - 0.5 * cos(TAU * t / LOOP_LEN))
            c2 = 1 + span * (0.5 + 0.5 * cos(TAU * 2 * t / LOOP_LEN + 0.7)) * 0.7
            for k in range(K):
                h = k + 1
                amps[k] = 0.12 / h + exp(-((h - c1) / 1.4) ** 2) * 0.5 / h ** 0.3 \
                    + exp(-((h - c2) / 1.0) ** 2) * 0.3 / h ** 0.3
        f = f0 * (1 + 0.0015 * sin(TAU * 2 * t / LOOP_LEN))
        ph += TAU * f / SR
        s = 0.0
        for k in range(K):
            s += amps[k] * sin((k + 1) * ph)
        out[i] = s
    return out


def r_ascension(root):
    rng = random.Random(seed_for("Ascension", root))
    f0 = midi_hz(root)
    sin, cos = math.sin, math.cos
    comps = []
    for j in range(-2, 5):
        for m, g, off in ((1.0, 1.0, 0.0), (1.5, 0.45, math.log2(1.5))):
            f = f0 * 2 ** j * m
            if f < 25 or f > NYQ_SAFE:
                continue
            comps.append([TAU * f / SR, rng.random() * TAU, g, j + off, 0.0,
                          TAU * rng.choice((3, 4, 5)) / LOOP_LEN])
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 64 == 0:
            c = -2 + 7 * ((t / LOOP_LEN) % 1.0)          # window climbs 7 octaves per loop, wraps
            for p in comps:
                w = 0.5 + 0.5 * cos(TAU * (p[3] - c) / 7)
                base = 0.35 if p[3] == 0 else 0.0           # keep the fundamental present
                p[4] = p[2] * (w * w + base) * (0.85 + 0.15 * sin(p[5] * t))
        s = 0.0
        for p in comps:
            s += p[4] * sin(p[0] * i + p[1])
        out[i] = s
    return out


def r_worntape(root):
    rng = random.Random(seed_for("WornTape", root))
    f0 = midi_hz(root)
    sin, tanh = math.sin, math.tanh
    harm = [(h, g) for h, g in ((0.5, 0.5), (1, 1.0), (2, 0.55), (3, 0.3), (4, 0.18), (6, 0.08)) if f0 * h < NYQ_SAFE]
    ph = 0.0
    lp = hp_prev = hp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        wow = 12 * sin(TAU * 4 * t / LOOP_LEN) + 3 * sin(TAU * 6.25 * t) + 2 * sin(TAU * 7.5 * t + 1)
        ph += TAU * f0 * 2 ** (wow / 1200) / SR
        s = 0.0
        for h, g in harm:
            s += g * sin(h * ph)
        dip = 1 - 0.25 * max(0.0, sin(TAU * t / LOOP_LEN + 2.0)) ** 8   # a worn spot once per loop
        s = tanh(1.8 * s * 0.5) * dip
        lp += 0.45 * (s - lp)
        nz = rng.uniform(-1, 1)
        hp = 0.95 * (hp + nz - hp_prev)
        hp_prev = nz
        out[i] = lp + hp * 0.015
    return out


def r_starfield(root):
    rng = random.Random(seed_for("Starfield", root))
    f0 = midi_hz(root)
    sin, cos = math.sin, math.cos
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        out[i] = 0.12 * sin(TAU * f0 * i / SR) + 0.05 * sin(TAU * 2 * f0 * i / SR)
    t = 0.0
    while t < LENGTH:
        t += rng.expovariate(38.0)
        h = rng.choice((1, 2, 2, 3, 4, 4, 5, 6, 8))
        f = f0 * h * 2 ** (rng.uniform(-6, 6) / 1200)
        while f > NYQ_SAFE:
            f /= 2
        dur = rng.uniform(0.08, 0.35)
        amp = rng.uniform(0.25, 1.0) / math.sqrt(h) * 0.35
        start, n = int(t * SR), int(dur * SR)
        inc, ph = TAU * f / SR, rng.random() * TAU
        for k in range(n):
            j = start + k
            if j >= TOTAL:
                break
            out[j] += amp * (0.5 - 0.5 * cos(TAU * k / n)) * sin(ph + inc * k)
    return out


def r_vapor(root):
    rng = random.Random(seed_for("Vapor", root))
    f0 = midi_hz(root)
    sin = math.sin
    scale = min(1.0, 1500.0 / f0)
    pc = pm = pc2 = pm2 = 0.0
    pc, pm, pc2, pm2 = (rng.random() * TAU for _ in range(4))
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        vib = 1 + 0.0023 * sin(TAU * 3 * t / LOOP_LEN)
        f = f0 * vib
        pc += TAU * f / SR
        pm += TAU * f * 1.0005 / SR
        pc2 += TAU * f * 2 / SR
        pm2 += TAU * f * 1.5 / SR
        i1 = scale * (1.6 + 1.3 * sin(TAU * t / LOOP_LEN))
        i2 = scale * (0.4 + 0.8 * (0.5 + 0.5 * sin(TAU * 2 * t / LOOP_LEN + 1.0)))
        out[i] = sin(pc + i1 * sin(pm)) + 0.35 * sin(pc2 + i2 * sin(pm2))
    return out


def r_windharp(root):
    rng = random.Random(seed_for("WindHarp", root))
    f0 = midi_hz(root)
    sin = math.sin
    combs = []
    for mult, gain, fb in ((1.0, 1.0, 0.997), (3.0, 0.4, 0.995)):
        f = f0 * mult
        if f > NYQ_SAFE * 0.5:
            continue
        d = SR / f - 0.5            # the averaging lowpass adds half a sample
        size = int(d) + 4
        combs.append({"buf": [0.0] * size, "w": 0, "d": d, "size": size, "g": gain, "fb": fb, "last": 0.0})
    lp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        gust = 0.3 + 0.7 * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN)) * (0.6 + 0.4 * sin(TAU * 3 * t / LOOP_LEN + 2))
        nz = rng.uniform(-1, 1)
        lp += 0.3 * (nz - lp)
        x = lp * gust * 0.05
        y = 0.0
        for c in combs:
            buf, size = c["buf"], c["size"]
            rp = c["w"] - c["d"]
            while rp < 0:
                rp += size
            a = int(rp)
            fr = rp - a
            d0 = buf[a % size] * (1 - fr) + buf[(a + 1) % size] * fr
            v = 0.5 * (d0 + c["last"])
            c["last"] = d0
            o = x + c["fb"] * v
            buf[c["w"]] = o
            c["w"] = (c["w"] + 1) % size
            y += c["g"] * o
        out[i] = y + x * 0.5
    return out


def r_cathedral(root):
    rng = random.Random(seed_for("Cathedral", root))
    f0 = midi_hz(root)
    sin = math.sin
    oscs = []
    for h, g in ((1, 1.0), (2, 0.7), (4, 0.45), (3, 0.25), (6, 0.15), (8, 0.12)):
        for ct in (-1.5, 0.0, 1.6):
            f = f0 * h * 2 ** (ct / 1200)
            if f < NYQ_SAFE:
                oscs.append((TAU * f / SR, rng.random() * TAU, g / 3))
    comb_d = [int(ms * SR / 1000) for ms in (29.7, 37.1, 41.1, 43.7)]
    combs = [[0.0] * d for d in comb_d]
    cidx = [0] * 4
    cdamp = [0.0] * 4
    ap_d = [int(ms * SR / 1000) for ms in (5.0, 1.7)]
    aps = [[0.0] * d for d in ap_d]
    aidx = [0] * 2
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        s = 0.0
        for inc, ph, g in oscs:
            s += g * sin(inc * i + ph)
        s *= 0.8 + 0.2 * sin(TAU * t / LOOP_LEN)
        wet = 0.0
        for k in range(4):
            buf, j = combs[k], cidx[k]
            y = buf[j]
            cdamp[k] = y * 0.6 + cdamp[k] * 0.4
            buf[j] = s * 0.25 + cdamp[k] * 0.84
            cidx[k] = (j + 1) % comb_d[k]
            wet += y
        for k in range(2):
            buf, j = aps[k], aidx[k]
            b = buf[j]
            y = -0.7 * wet + b
            buf[j] = wet + 0.7 * y
            aidx[k] = (j + 1) % ap_d[k]
            wet = y
        out[i] = s * 0.7 + wet * 0.5
    return out


def r_pixelhaze(root):
    rng = random.Random(seed_for("PixelHaze", root))
    f0 = midi_hz(root)
    sin = math.sin
    osc = [[rng.random(), f0 * 2 ** (-12 / 1200), 1.0], [rng.random(), f0 * 2 ** (12 / 1200), 1.0],
           [rng.random(), f0 * 0.5, 0.5]]
    acc = hold = lp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        width = 0.5 + 0.3 * sin(TAU * 2 * t / LOOP_LEN)
        s = 0.0
        for o in osc:
            dt = o[1] / SR
            o[0] = (o[0] + dt) % 1.0
            p2 = (o[0] + width) % 1.0
            s += o[2] * (((2 * o[0] - 1) - polyblep(o[0], dt)) - ((2 * p2 - 1) - polyblep(p2, dt))) * 0.5
        s *= 0.4
        rate = 7000 + 4000 * sin(TAU * t / LOOP_LEN)
        acc += rate / SR
        if acc >= 1.0:
            acc -= 1.0
            hold = round(s * 31) / 31
        lp += 0.55 * (hold - lp)
        out[i] = lp
    return out


# ================================================================== modular-style pads
# Shared effects: a three-tap chorus and a four-line feedback delay network (Householder mix).

def chorus(x, mix=0.5, base_ms=14.0, depth_ms=5.0):
    sin = math.sin
    taps = ((1, 0.0), (2, 2.1), (3, 4.2))     # LFO cycles per loop, phase
    out = list(x)
    for i in range(len(x)):
        t = i / SR
        acc = 0.0
        for c, p in taps:
            r = i - (base_ms + depth_ms * sin(TAU * c * t / LOOP_LEN + p)) * SR / 1000
            if r < 0:
                continue
            a = int(r)
            fr = r - a
            acc += x[a] * (1 - fr) + x[a + 1] * fr
        out[i] = x[i] * (1 - 0.5 * mix) + acc / 3 * mix
    return out


def fdn(x, mix=0.35, size=1.0, fb=0.86, damp=0.35):
    lens = [int(ms * size * SR / 1000) for ms in (37.1, 47.3, 53.9, 67.7)]
    bufs = [[0.0] * n for n in lens]
    idx = [0] * 4
    lp = [0.0] * 4
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        o0, o1, o2, o3 = bufs[0][idx[0]], bufs[1][idx[1]], bufs[2][idx[2]], bufs[3][idx[3]]
        lp[0] = o0 * (1 - damp) + lp[0] * damp
        lp[1] = o1 * (1 - damp) + lp[1] * damp
        lp[2] = o2 * (1 - damp) + lp[2] * damp
        lp[3] = o3 * (1 - damp) + lp[3] * damp
        s = (lp[0] + lp[1] + lp[2] + lp[3]) * 0.5
        for k in range(4):
            bufs[k][idx[k]] = v * 0.5 + fb * (lp[k] - s)
            idx[k] += 1
            if idx[k] == lens[k]:
                idx[k] = 0
        out[i] = v * (1 - mix) + (o0 + o1 + o2 + o3) * 0.5 * mix
    return out


def saw_stack(f0, cents, rng, drift_ct=3.0):
    """Band-limited detuned saws, each drifting on its own loop-locked cycle."""
    sin = math.sin
    vs = [[rng.random(), f0 * 2 ** (c / 1200), TAU * rng.choice((1, 2, 3)) / LOOP_LEN, rng.random() * TAU] for c in cents]
    g = 1 / len(vs)
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        s = 0.0
        for v in vs:
            dt = v[1] * (1 + drift_ct / 1731 * sin(v[2] * t + v[3])) / SR
            v[0] += dt
            if v[0] >= 1.0:
                v[0] -= 1.0
            s += (2 * v[0] - 1) - polyblep(v[0], dt)
        out[i] = s * g
    return out


def r_foldbloom(root):
    """West-coast: two detuned sines through a wavefolder whose depth blooms and recedes."""
    rng = random.Random(seed_for("FoldBloom", root))
    f0 = midi_hz(root)
    sin = math.sin
    gmax = max(1.2, min(5.0, 5000.0 / f0))
    vs = [(TAU * f0 * 2 ** (c / 1200) / SR, rng.random() * TAU, ph) for c, ph in ((-7, 0.0), (7, 2.4), (0, 4.1))]
    lp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        s = 0.0
        for inc, p0, lph in vs:
            depth = 1 + (gmax - 1) * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN + lph)) * min(t / 3.0, 1.0)
            x = sin(inc * i + p0) + 0.3 * sin(2 * inc * i + p0)
            s += sin(depth * x * 1.4)
        s /= 3
        lp += (0.15 + 0.5 * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN))) * (s - lp)   # low-pass-gate feel
        out[i] = lp
    return fdn(chorus(out, 0.4), 0.4)


def r_crosscurrent(root):
    """Two oscillators frequency-modulating each other (through-zero style), driven and filtered."""
    rng = random.Random(seed_for("CrossCurrent", root))
    f0 = midi_hz(root)
    sin, tanh = math.sin, math.tanh
    scale = min(1.0, 900.0 / f0)
    pa, pb = rng.random() * TAU, rng.random() * TAU
    fb_ = f0 * 2 + 1 / LOOP_LEN          # beats once per loop
    ya = yb = lp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        ia = scale * (0.3 + 1.2 * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN)))
        ib = scale * (0.1 + 0.6 * (0.5 + 0.5 * sin(TAU * 2 * t / LOOP_LEN + 1.7)))
        pa += TAU * f0 * (1 + ia * yb) / SR
        pb += TAU * fb_ * (1 + ib * ya) / SR
        ya, yb = sin(pa), sin(pb)
        s = tanh(1.6 * (ya + 0.4 * yb))
        lp += 0.25 * (s - lp)
        out[i] = lp
    return fdn(chorus(out, 0.45), 0.4, size=1.3)


def r_moltenladder(root):
    """Supersaw into a driven four-pole ladder, resonance riding the edge of self-oscillation."""
    rng = random.Random(seed_for("MoltenLadder", root))
    f0 = midi_hz(root)
    sin, tanh, exp = math.sin, math.tanh, math.exp
    src = saw_stack(f0, (-17, -8, -3, 0, 4, 9, 16), rng, 4.0)
    s1 = s2 = s3 = s4 = 0.0
    lo, hi = max(f0 * 1.2, 120.0), min(f0 * 14, 7000.0)
    g = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 16 == 0:
            m = (0.5 - 0.5 * sin(TAU * t / LOOP_LEN + 1.0)) * 0.75 + 0.25 * (0.5 + 0.5 * sin(TAU * 3 * t / LOOP_LEN))
            fc = lo * (hi / lo) ** (m * min(t / 2.5, 1.0))
            g = 1 - exp(-TAU * fc / SR)
            res = 3.0 + 0.7 * (0.5 + 0.5 * sin(TAU * 2 * t / LOOP_LEN))
        x = tanh(1.8 * src[i] - res * s4)
        s1 += g * (x - tanh(s1))
        s2 += g * (tanh(s1) - tanh(s2))
        s3 += g * (tanh(s2) - tanh(s3))
        s4 += g * (tanh(s3) - tanh(s4))
        out[i] = s4
    return fdn(out, 0.3)


def r_phasefield(root):
    """Seven-voice supersaw through a six-stage feedback phaser sweeping across the loop."""
    rng = random.Random(seed_for("Phasefield", root))
    f0 = midi_hz(root)
    sin, tan = math.sin, math.tan
    src = saw_stack(f0, (-24, -15, -7, 0, 6, 14, 23), rng, 5.0)
    zs = [0.0] * 6
    last = 0.0
    a = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 16 == 0:
            fc = 200 * (40 ** (0.5 - 0.5 * sin(TAU * t / LOOP_LEN)))   # 200 Hz .. 8 kHz
            w = tan(math.pi * min(fc, 0.45 * SR) / SR)
            a = (w - 1) / (w + 1)
        x = src[i] + 0.65 * last
        for k in range(6):
            y = a * x + zs[k]
            zs[k] = x - a * y
            x = y
        last = x
        out[i] = 0.5 * (src[i] + x)
    return fdn(out, 0.3, size=1.2)


def r_aurora(root):
    """A shimmering chord (root, fifth, octave, ninth, twelfth) of soft voices, each swelling on its own."""
    rng = random.Random(seed_for("Aurora", root))
    f0 = midi_hz(root)
    sin = math.sin
    voices = []
    for ratio, g in ((1.0, 1.0), (1.5, 0.7), (2.0, 0.6), (2.25, 0.4), (3.0, 0.35), (4.0, 0.2), (6.0, 0.12)):
        for ct in (-6.0, 5.0):
            f = f0 * ratio * 2 ** (ct / 1200)
            if f < NYQ_SAFE / 3:
                voices.append([TAU * f / SR, rng.random() * TAU, g, TAU * rng.choice((1, 2, 3)) / LOOP_LEN, rng.random() * TAU, 0.0])
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        if i % 64 == 0:
            for v in voices:
                v[5] = v[2] * (0.35 + 0.65 * (0.5 + 0.5 * sin(v[3] * t + v[4])) ** 2)
        s = 0.0
        for v in voices:
            p = v[0] * i + v[1]
            s += v[5] * (sin(p) + 0.18 * sin(3 * p))
        out[i] = s
    return fdn(chorus(out, 0.5), 0.55, size=1.6, fb=0.9)


def r_ringgarden(root):
    """Ring modulation of a two-partial tone by a slowly wandering fifth, under a swept bandpass."""
    rng = random.Random(seed_for("RingGarden", root))
    f0 = midi_hz(root)
    sin = math.sin
    pa, pm = rng.random() * TAU, rng.random() * TAU
    lp = bp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        pa += TAU * f0 / SR
        pm += TAU * f0 * (1.5 + 0.003 * sin(TAU * t / LOOP_LEN)) / SR
        carrier = sin(pa) + 0.5 * sin(2 * pa)
        ring = carrier * sin(pm)
        mixv = 0.5 + 0.5 * sin(TAU * t / LOOP_LEN + 2.0)
        s = carrier * (1 - mixv) * 0.6 + ring * mixv
        fc = min(f0 * (2 + 6 * (0.5 + 0.5 * sin(TAU * 2 * t / LOOP_LEN))), 8000.0)
        g = 2 * sin(math.pi * fc / SR)
        hp = s - lp - 0.7 * bp
        bp += g * hp
        lp += g * bp
        out[i] = 0.6 * lp + 0.6 * bp
    return fdn(chorus(out, 0.4), 0.45, size=1.4)


def r_slewdrift(root):
    """Random stepped voltages (sample and hold, 16 steps per loop) slewed into a resonant filter on pulses."""
    rng = random.Random(seed_for("SlewDrift", root))
    f0 = midi_hz(root)
    sin = math.sin
    steps = [rng.random() for _ in range(16)]
    osc = [[rng.random(), f0 * 2 ** (-8 / 1200), 1.0], [rng.random(), f0 * 2 ** (8 / 1200), 1.0], [rng.random(), f0 * 0.5, 0.6]]
    cv = steps[0]
    lo, hi = max(f0 * 1.5, 150.0), min(f0 * 12, 7500.0)
    lp = bp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        target = steps[int(t / (LOOP_LEN / 16)) % 16]
        cv += (target - cv) * 0.00015                   # slew (~140 ms)
        width = 0.5 + 0.3 * sin(TAU * t / LOOP_LEN)
        s = 0.0
        for o in osc:
            dt = o[1] / SR
            o[0] = (o[0] + dt) % 1.0
            p2 = (o[0] + width) % 1.0
            s += o[2] * (((2 * o[0] - 1) - polyblep(o[0], dt)) - ((2 * p2 - 1) - polyblep(p2, dt))) * 0.5
        fc = lo * (hi / lo) ** cv
        g = 2 * sin(math.pi * fc / SR)
        hp = s * 0.35 - lp - 0.25 * bp
        bp += g * hp
        lp += g * bp
        out[i] = math.tanh(1.5 * lp)
    return fdn(chorus(out, 0.45), 0.4)


def r_nebula(root):
    """Saws and breath drowned in a long modulated-feeling reverb: more space than source."""
    rng = random.Random(seed_for("Nebula", root))
    f0 = midi_hz(root)
    sin = math.sin
    src = saw_stack(f0, (-11, 0, 12), rng, 6.0)
    lp = 0.0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        a = 0.03 + 0.25 * (0.5 + 0.5 * sin(TAU * t / LOOP_LEN))
        lp += a * (src[i] + rng.uniform(-0.15, 0.15) - lp)
        out[i] = lp
    return fdn(chorus(out, 0.5, base_ms=18, depth_ms=7), 0.7, size=2.2, fb=0.93, damp=0.45)


def r_swarm(root):
    """Eighteen sine voices around the first harmonics, each wandering in pitch and level: a living chorus."""
    rng = random.Random(seed_for("Swarm", root))
    f0 = midi_hz(root)
    sin = math.sin
    voices = []
    for _ in range(18):
        h = rng.choice((1, 1, 1, 1, 2, 2, 2, 3, 4, 0.5))
        if f0 * h > NYQ_SAFE:
            h = 1
        voices.append([f0 * h, rng.random() * TAU, rng.uniform(6, 15), TAU * rng.choice((1, 2, 3)) / LOOP_LEN,
                       rng.random() * TAU, TAU * rng.choice((1, 2)) / LOOP_LEN, rng.random() * TAU, 1 / h ** 0.7])
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        s = 0.0
        for v in voices:
            f = v[0] * (1 + v[2] / 1731 * sin(v[3] * t + v[4]))
            v[1] += TAU * f / SR
            s += v[7] * (0.4 + 0.6 * (0.5 + 0.5 * sin(v[5] * t + v[6]))) * sin(v[1])
        out[i] = s
    return fdn(chorus(out, 0.35), 0.35, size=1.3)


def r_morphtide(root):
    """Waveshape morph sine > triangle > saw > square around the loop, detuned pair plus sub, through a tuned comb."""
    rng = random.Random(seed_for("MorphTide", root))
    f0 = midi_hz(root)
    sin = math.sin
    osc = [[rng.random(), f0 * 2 ** (c / 1200)] for c in (-9.0, 9.0)]
    d = SR / (f0 * 2)
    size = int(d) + 4
    buf = [0.0] * size
    w = 0
    out = [0.0] * TOTAL
    for i in range(TOTAL):
        t = i / SR
        pos = (t / LOOP_LEN * 4) % 4
        k = int(pos)
        fr = pos - k
        fr = fr * fr * (3 - 2 * fr)
        s = 0.0
        for o in osc:
            dt = o[1] / SR
            o[0] = (o[0] + dt) % 1.0
            ph = o[0]
            sine = sin(TAU * ph)
            tri = 4 * abs(ph - 0.5) - 1
            saw = (2 * ph - 1) - polyblep(ph, dt)
            p2 = (ph + 0.5) % 1.0
            sq = (saw - ((2 * p2 - 1) - polyblep(p2, dt))) * 0.5
            shapes = (sine, tri, saw * 0.8, sq * 0.7)
            s += shapes[k] * (1 - fr) + shapes[(k + 1) % 4] * fr
        s = s * 0.5 + 0.35 * sin(TAU * f0 * 0.5 * t)
        rp = w - d
        if rp < 0:
            rp += size
        a = int(rp)
        f2 = rp - a
        dl = buf[a % size] * (1 - f2) + buf[(a + 1) % size] * f2
        y = s + 0.6 * (0.5 + 0.4 * sin(TAU * t / LOOP_LEN)) * dl
        buf[w] = y
        w = (w + 1) % size
        out[i] = y
    return fdn(chorus(out, 0.45), 0.4, size=1.2)


PADS = {
    "SlowTide": (r_slowtide, "dark, slowly breathing pad: detuned saws and a drifting pulse through a swaying lowpass"),
    "VowelChoir": (r_vowelchoir, "synthetic choir: buzzy voices through formants gliding a > o > u > e"),
    "BowedMetal": (r_bowedmetal, "bowed plate: inharmonic partials with slow beating, bow noise"),
    "SpectralScan": (r_spectralscan, "additive harmonics with two spectral peaks sweeping the series"),
    "Ascension": (r_ascension, "endlessly rising brightness: a Shepard-style octave/fifth stack, in tune"),
    "WornTape": (r_worntape, "soft drawbar tones on worn tape: wow, flutter, saturation, hiss"),
    "Starfield": (r_starfield, "granular cloud of short harmonic sine grains over a faint bed"),
    "Vapor": (r_vapor, "two FM pairs with slowly breathing indices"),
    "WindHarp": (r_windharp, "aeolian string: noise gusts blown through tuned feedback combs"),
    "Cathedral": (r_cathedral, "detuned organ ranks in a small diffuse reverb"),
    "PixelHaze": (r_pixelhaze, "detuned squares through a sweeping sample-and-hold and 6-bit quantize"),
    "FoldBloom": (r_foldbloom, "west-coast wavefolder blooming and receding, low-pass-gate feel, chorus and reverb"),
    "CrossCurrent": (r_crosscurrent, "two oscillators cross-modulating each other, driven, chorus and reverb"),
    "MoltenLadder": (r_moltenladder, "supersaw into a driven ladder filter at the edge of self-oscillation"),
    "Phasefield": (r_phasefield, "seven-voice supersaw through a sweeping six-stage feedback phaser"),
    "Aurora": (r_aurora, "shimmering chord of soft voices (root, fifth, octave, ninth), each swelling, big reverb"),
    "RingGarden": (r_ringgarden, "ring modulation by a wandering fifth under a swept bandpass"),
    "SlewDrift": (r_slewdrift, "random stepped voltages slewed into a resonant filter on detuned pulses"),
    "Nebula": (r_nebula, "saws and breath drowned in a long reverb: more space than source"),
    "Swarm": (r_swarm, "eighteen wandering sine voices around the first harmonics: a living chorus"),
    "MorphTide": (r_morphtide, "waveshape morph sine > triangle > saw > square through a tuned comb"),
}


# ================================================================== output

def normalize(x, peak=0.8):
    m = max(abs(v) for v in x) or 1.0
    g = peak / m
    fi = int(0.005 * SR)
    return [v * g * min(i / fi, 1.0) for i, v in enumerate(x)]


def dc_block(x, cutoff=15.0):
    r = math.exp(-TAU * cutoff / SR)
    y, prev_x, prev_y = [0.0] * len(x), 0.0, 0.0
    for i, v in enumerate(x):
        prev_y = v - prev_x + r * prev_y
        prev_x = v
        y[i] = prev_y
    return y


def level(x, target_rms=0.22, max_peak=0.9):
    """Match loudness across pads (RMS of the loop region), capped by peak."""
    ls = int(LOOP_START * SR)
    rms = math.sqrt(sum(v * v for v in x[ls:]) / (len(x) - ls)) or 1.0
    peak = max(abs(v) for v in x) or 1.0
    g = min(target_rms / rms, max_peak / peak)
    fi = int(0.005 * SR)
    return [v * g * min(i / fi, 1.0) for i, v in enumerate(x)]


def bake_loop(x):
    ls, le = int(LOOP_START * SR), int(LOOP_END * SR)
    L, X = le - ls, int(XFADE * SR)
    src = x[:]
    for i in range(le - X, le):
        t = (i - (le - X)) / X
        x[i] = src[i] * math.cos(t * math.pi / 2) + src[i - L] * math.sin(t * math.pi / 2)
    return x, ls, le - 1


def write_wav(path, x):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(3)
        w.setframerate(SR)
        frames = bytearray()
        for v in x:
            iv = max(-8388608, min(8388607, int(round(v * 8388607))))
            frames += struct.pack("<i", iv)[:3]
        w.writeframes(bytes(frames))


def write_flac(path, x):
    tmp = path.with_suffix(".tmp.wav")
    write_wav(tmp, x)
    try:
        if shutil.which("afconvert"):
            cmd = ["afconvert", "-f", "flac", "-d", "flac", str(tmp), str(path)]
        elif shutil.which("flac"):
            cmd = ["flac", "-s", "-f", "-o", str(path), str(tmp)]
        else:
            raise SystemExit("need afconvert (macOS) or the flac CLI to encode FLAC")
        subprocess.run(cmd, check=True)
    finally:
        tmp.unlink(missing_ok=True)


def render_zone(job):
    name, idx, root, out_dir = job
    x = PADS[name][0](root)
    # SlowTide keeps its original peak normalisation (unchanged output); the rest are DC-blocked
    # and loudness-matched.
    x = normalize(x) if name == "SlowTide" else level(dc_block(x))
    x, ls, le = bake_loop(x)
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), ls, le


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Pads"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(PADS)
    for n in names:
        if n not in PADS:
            raise SystemExit(f"unknown pad '{n}' (have: {', '.join(PADS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(n, i, r, str(out_dir)) for n in names for i, r in enumerate(ROOTS, start=1)]
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs)

    for n in names:
        lines = [
            f"// {n}: {PADS[n][1]}. Generated by tools/gen_pads.py.",
            "// Suggested amp envelope in the preset: attack ~2.5 s, sustain full, release ~4 s.",
            "",
            "<group>",
        ]
        for name, idx, root, fname, length, ls, le in results:
            if name != n:
                continue
            lo = 0 if idx == 1 else root - 3
            hi = 127 if idx == len(ROOTS) else root + 2
            lines.append(
                f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} "
                f"offset=0 end={length - 1} loop_mode=loop_continuous loop_start={ls} loop_end={le}"
            )
        (out_dir / f"{n}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {n}.sfz")


if __name__ == "__main__":
    main()
