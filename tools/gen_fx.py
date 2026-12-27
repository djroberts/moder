#!/usr/bin/env python3
"""Generate original FX multisamples in presets/Multisamples/Fx (stdlib only, deterministic).

One sample per FX across the whole keyboard (pitch_keycenter 60: play higher / lower to transpose),
48 kHz 24-bit mono FLAC plus <Name>.sfz. Two kinds:
  one-shots  (loop_mode=one_shot, ring out fully): risers, drops, impacts, zaps, ...
  textures   (loop_mode=loop_continuous): 10 s, loop 2..10 s with an equal-power crossfade baked in
             (their content is noise-like, so equal power keeps the level); slow movement is locked
             to the 8 s loop.

Usage: python3 tools/gen_fx.py [--out DIR] [Name ...]   (default: all)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, dc_block, fdn, polyblep, seed_for, write_flac  # noqa: E402

sin, cos, exp, tanh = math.sin, math.cos, math.exp, math.tanh
LOOP_START, LOOP_LEN, TEX_LEN, XFADE = 2.0, 8.0, 10.0, 1.5


def N(sec):
    return int(sec * SR)


def svf(x, fc_fn, q=0.7, mode="bp", every=16):
    """Chamberlin state-variable filter, cutoff (Hz) as a function of seconds. q is damping (lower = sharper)."""
    lp = bp = 0.0
    g = 0.0
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        if i % every == 0:
            g = 2 * sin(math.pi * min(max(fc_fn(i / SR), 10.0), SR * 0.2) / SR)
        hp = v - lp - q * bp
        bp += g * hp
        lp += g * bp
        out[i] = bp if mode == "bp" else lp if mode == "lp" else hp
    return out


def noise(n, rng):
    u = rng.uniform
    return [u(-1, 1) for _ in range(n)]


def resonate(out, f, amp, t60, start=0):
    """Add a decaying sine (damped resonator) at sample `start`."""
    if f <= 20 or f >= 0.45 * SR:
        return
    r = exp(-6.91 / (t60 * SR))
    w = TAU * f / SR
    c1, c2 = 2 * r * cos(w), r * r
    y2, y1 = 0.0, amp * r * sin(w)
    for k in range(start + 1, len(out)):
        out[k] += y1
        y = c1 * y1 - c2 * y2
        y2, y1 = y1, y
        if (k - start) & 1023 == 0 and abs(y1) + abs(y2) < 1e-7:
            break


# ================================================================== one-shots

def fx_whiteriser(rng):
    T = 8.0
    x = noise(N(T), rng)
    x = svf(x, lambda t: 200 * 60 ** ((t / T) ** 1.5), q=0.5)
    x = [v * (i / len(x)) ** 2 for i, v in enumerate(x)]
    return fdn(x, 0.3, size=1.4)


def fx_downlifter(rng):
    T = 5.0
    x = noise(N(T), rng)
    x = svf(x, lambda t: 12000 * (150 / 12000) ** ((t / T) ** 0.6), q=0.5)
    x = [v * (1 - i / len(x)) ** 1.5 for i, v in enumerate(x)]
    return fdn(x, 0.3, size=1.4)


def fx_subdrop(rng):
    n, ph = N(3.0), 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        ph += TAU * (30 + 130 * exp(-t / 0.45)) / SR
        out[i] = tanh(1.8 * sin(ph)) * exp(-t / 1.2)
    return out


def fx_boomimpact(rng):
    n, ph = N(5.0), 0.0
    out = [0.0] * n
    nz = svf(noise(N(0.5), rng), lambda t: 2500 * exp(-t / 0.08) + 120, q=0.8, mode="lp")
    for i in range(n):
        t = i / SR
        ph += TAU * (34 + 40 * exp(-t / 0.12)) / SR
        out[i] = tanh(2.0 * sin(ph)) * exp(-t / 1.0)
        if i < len(nz):
            out[i] += nz[i] * 1.5 * exp(-t / 0.12)
    return fdn(out, 0.4, size=2.0, fb=0.88)


def fx_reversecymbal(rng):
    T = 3.5
    x = svf(noise(N(T), rng), lambda t: 7000, q=0.9, mode="hp")
    ring = [0.0] * len(x)
    for f in (3170, 4410, 5530, 6980, 8120):
        resonate(ring, f, 0.02, 3.0)
    ring.reverse()                                   # the metallic partials swell in too
    x = [x[i] * 0.6 + ring[i] for i in range(len(x))]
    n = len(x)
    return [v * (exp(4 * i / n) - 1) / (exp(4) - 1) * (1 if i < n - N(0.01) else (n - i) / N(0.01)) for i, v in enumerate(x)]


def fx_laserzap(rng):
    n, ph = N(0.7), rng.random()
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        f = 3200 * exp(-t / 0.06) + 90
        dt = f / SR
        ph = (ph + dt) % 1.0
        out[i] = ((2 * ph - 1) - polyblep(ph, dt)) * exp(-t / 0.22)
    return fdn(out, 0.2, size=0.6)


def fx_sirenrise(rng):
    T, ph = 4.0, 0.0
    n = N(T)
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        ph += TAU * (300 + 900 * (t / T) + 70 * sin(TAU * 6 * t)) / SR
        out[i] = (sin(ph) + 0.3 * sin(3 * ph)) * min(t / 0.5, 1.0) * min((T - t) / 0.1, 1.0)
    return fdn(out, 0.25)


def fx_tapestop(rng):
    T = 2.2
    n = N(T)
    phs = [rng.random() for _ in range(3)]
    freqs = (130.8, 196.0, 261.6)
    lp, out, pos = 0.0, [0.0] * n, 0.0
    for i in range(n):
        t = i / SR
        speed = 1.0 if t < 0.4 else max(0.0, 1 - ((t - 0.4) / 1.6)) ** 1.8
        s = 0.0
        for k, f in enumerate(freqs):
            dt = f * speed / SR
            phs[k] = (phs[k] + dt) % 1.0
            s += (2 * phs[k] - 1) - (polyblep(phs[k], dt) if dt > 0 else 0)
        lp += (0.05 + 0.4 * speed) * (s / 3 - lp)
        out[i] = lp * (0.2 + 0.8 * speed)
    return out


def fx_glitchstutter(rng):
    step = 60 / 130 / 4
    n = N(step * 16)
    out = [0.0] * n
    prev = None
    for s in range(16):
        a, ln = N(s * step), N(step)
        kind = rng.choice(("tone", "noise", "repeat", "repeat", "silence", "tone"))
        if kind == "repeat" and prev is not None:
            seg = prev
        elif kind == "tone":
            f = 220 * 2 ** (rng.randrange(0, 24) / 12)
            seg = [(1 if (k * f / SR) % 1 < 0.5 else -1) * 0.5 for k in range(ln)]
        elif kind == "noise":
            seg = [rng.uniform(-1, 1) * 0.6 for _ in range(ln)]
        else:
            seg = [0.0] * ln
        chop = rng.choice((1, 2, 4))
        for k in range(ln):
            sub = ln // chop
            e = 1.0 if (k % sub) < sub * 0.8 else 0.0
            if a + k < n:
                out[a + k] = seg[k % len(seg)] * e
        prev = seg
    return svf(out, lambda t: 6000, q=1.2, mode="lp")


def fx_shepardriser(rng):
    T = 8.0
    n = N(T)
    out = [0.0] * n
    phs = [0.0] * 8
    for i in range(n):
        t = i / SR
        s = 0.0
        for k in range(8):
            pos = (k + t / 4.0) % 8                       # one octave every 4 s, wrapping over 8 octaves
            f = 40 * 2 ** pos
            phs[k] += TAU * f / SR
            w = 0.5 - 0.5 * cos(TAU * pos / 8)
            s += w * w * sin(phs[k])
        out[i] = s * (0.3 + 0.7 * t / T)
    return fdn(out, 0.3, size=1.3)


def fx_fmsweep(rng):
    T = 3.0
    n, pc, pm = N(T), 0.0, 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        f = 100 * 20 ** (t / T)
        pc += TAU * f / SR
        pm += TAU * f * 1.41 / SR
        out[i] = sin(pc + 6 * (t / T) * sin(pm)) * min(t / 0.05, 1) * min((T - t) / 0.2, 1)
    return fdn(out, 0.25)


def fx_metalhit(rng):
    n = N(3.5)
    out = [0.0] * n
    for r, a in ((1, 1), (1.59, 0.8), (2.14, 0.7), (2.30, 0.6), (2.65, 0.5), (3.16, 0.4), (3.5, 0.35), (4.06, 0.3), (5.2, 0.2)):
        for d in (-0.002, 0.002):
            resonate(out, 310 * r * (1 + d), a * 0.5, 2.8 / r ** 0.6)
    nz = svf(noise(N(0.03), rng), lambda t: 5000, q=0.6, mode="hp")
    for i, v in enumerate(nz):
        out[i] += v * exp(-i / SR / 0.006) * 0.4
    return fdn(out, 0.2)


def fx_waterdrops(rng):
    n = N(3.0)
    out = [0.0] * n
    for _ in range(7):
        st = N(rng.uniform(0, 2.4))
        f0, a = rng.uniform(600, 1100), rng.uniform(0.4, 1.0)
        ph = 0.0
        for k in range(N(0.12)):
            t = k / SR
            ph += TAU * f0 * (1 + 1.6 * (1 - exp(-t / 0.02))) / SR
            if st + k < n:
                out[st + k] += a * sin(ph) * exp(-t / 0.035)
    return fdn(out, 0.3, size=0.9)


def fx_thunder(rng):
    T = 7.0
    n = N(T)
    rumble = svf(noise(n, rng), lambda t: 160, q=0.9, mode="lp")
    crack = svf(noise(n, rng), lambda t: 2500, q=0.8, mode="bp")
    out = [0.0] * n
    bursts = [rng.uniform(0.0, 1.2) for _ in range(5)]
    for i in range(n):
        t = i / SR
        env = (1 - exp(-t / 0.3)) * exp(-t / 2.2)
        c = sum(exp(-abs(t - b) / 0.04) for b in bursts)
        out[i] = rumble[i] * 4 * env + crack[i] * c * 0.8 * env
    return fdn(out, 0.35, size=2.0)


def fx_whoosh(rng):
    T = 1.6
    x = noise(N(T), rng)
    x = svf(x, lambda t: 300 + 5500 * sin(math.pi * t / T) ** 2, q=0.6)
    return [v * sin(math.pi * i / len(x)) ** 2 for i, v in enumerate(x)]


def fx_bitimpact(rng):
    n, ph = N(1.2), 0.0
    out = [0.0] * n
    hold, acc = 0.0, 0.0
    for i in range(n):
        t = i / SR
        ph += (55 + 400 * exp(-t / 0.05)) / SR
        s = (1 if ph % 1 < 0.5 else -1) * exp(-t / 0.35) + rng.uniform(-1, 1) * exp(-t / 0.05)
        acc += 6000 / SR
        if acc >= 1:
            acc -= 1
            hold = round(s * 7) / 7
        out[i] = hold
    return svf(out, lambda t: 7000, q=1.0, mode="lp")


def fx_snarerollriser(rng):
    T = 6.0
    n = N(T)
    out = [0.0] * n
    t = 0.0
    while t < T:
        rate = 4 * 8 ** (t / T)
        f = 180 * 3 ** (t / T)
        amp = 0.2 + 0.8 * (t / T) ** 1.5
        st = N(t)
        for k in range(N(0.06)):
            if st + k >= n:
                break
            tt = k / SR
            out[st + k] += amp * (rng.uniform(-1, 1) * 0.7 + 0.5 * sin(TAU * f * tt)) * exp(-tt / 0.02)
        t += 1 / rate
    return fdn(out, 0.25)


def fx_radarping(rng):
    n = N(3.5)
    dry = [sin(TAU * 1200 * i / SR) * exp(-i / SR / 0.12) for i in range(n)]
    out = list(dry)
    d = N(0.36)
    for i in range(d, n):
        out[i] += 0.5 * out[i - d] * 0.9
    out = svf(out, lambda t: 3000, q=1.2, mode="lp")
    return fdn(out, 0.25)


def fx_teleport(rng):
    T = 2.5
    n, pc, pr = N(T), 0.0, 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        pc += TAU * 200 * 15 ** (t / T) / SR
        pr += TAU * (37 + 300 * t / T) / SR
        out[i] = sin(pc) * sin(pr) * sin(math.pi * t / T)
    return fdn(out, 0.35, size=1.2)


def fx_boing(rng):
    n, ph = N(1.4), 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        ph += TAU * 180 * (1 + 0.45 * exp(-t / 0.35) * sin(TAU * 11 * t)) / SR
        out[i] = (sin(ph) + 0.25 * sin(2 * ph)) * exp(-t / 0.4) * min(t / 0.002, 1)
    return out


# ================================================================== loop textures (10 s, loop 2..10)

def _gust(t, a=0.0):
    return 0.5 + 0.3 * sin(TAU * t / LOOP_LEN + a) + 0.2 * sin(TAU * 3 * t / LOOP_LEN + 1.3 + a)


def tx_windloop(rng):
    n = N(TEX_LEN)
    x = svf(noise(n, rng), lambda t: 250 + 1100 * _gust(t), q=0.35)
    return [v * (0.3 + 0.7 * _gust(i / SR)) for i, v in enumerate(x)]


def tx_rainloop(rng):
    n = N(TEX_LEN)
    bed = svf(noise(n, rng), lambda t: 3000, q=0.9, mode="bp")
    out = [v * 0.25 for v in bed]
    for _ in range(int(140 * TEX_LEN)):
        st, a = rng.randrange(n - 600), rng.uniform(0.1, 1.0)
        f = rng.uniform(2000, 7000)
        for k in range(500):
            out[st + k] += a * sin(TAU * f * k / SR) * exp(-k / 70.0) * 0.4
    return out


def tx_radiostatic(rng):
    n = N(TEX_LEN)
    hiss = svf(noise(n, rng), lambda t: 2200, q=1.0)
    out = [0.0] * n
    ph = 0.0
    for i in range(n):
        t = i / SR
        ph += TAU * (900 + 700 * sin(TAU * t / LOOP_LEN)) / SR
        crackle = rng.uniform(-1, 1) if rng.random() < 0.002 else 0.0
        out[i] = hiss[i] * (0.6 + 0.4 * sin(TAU * 2 * t / LOOP_LEN)) + 0.12 * sin(ph) * _gust(t, 2) + crackle * 0.8
    return out


def tx_vinylcrackle(rng):
    n = N(TEX_LEN)
    hiss = svf(noise(n, rng), lambda t: 6000, q=1.2, mode="hp")
    rumble = svf(noise(n, rng), lambda t: 60, q=1.0, mode="lp")
    out = [hiss[i] * 0.05 + rumble[i] * 0.6 for i in range(n)]
    for _ in range(int(35 * TEX_LEN)):
        st, a = rng.randrange(n - 200), rng.uniform(0.1, 1.0) ** 2
        for k in range(120):
            out[st + k] += a * rng.uniform(-1, 1) * exp(-k / 15.0)
    return out


def tx_spacedrone(rng):
    n = N(TEX_LEN)
    out = [0.0] * n
    f0 = 65.4
    parts = [(f0, 1.0), (f0 * 1.5, 0.6), (f0 * 2, 0.5), (f0 * 3, 0.25), (f0 * 4.02, 0.15)]
    wash = svf(noise(n, rng), lambda t: 400 + 1500 * _gust(t), q=0.3)
    for i in range(n):
        t = i / SR
        s = 0.0
        for k, (f, a) in enumerate(parts):
            for d in (-1, 1):
                s += a * sin(TAU * (f + d * (k + 1) / LOOP_LEN) * t)
        out[i] = s * 0.2 + wash[i] * 0.4
    return fdn(out, 0.55, size=2.0, fb=0.9)


def tx_machinehum(rng):
    n = N(TEX_LEN)
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        s = sum((1.0 if h % 2 else 0.4) / h * sin(TAU * 60 * h * t) for h in range(1, 12))
        whine = 0.08 * sin(TAU * (1200 + 20 * sin(TAU * t / LOOP_LEN)) * t)
        rattle = 1 + 0.15 * sin(TAU * 66 * t / LOOP_LEN)
        out[i] = tanh(1.5 * s * 0.4) * rattle + whine + rng.uniform(-0.02, 0.02)
    return out


def tx_datastream(rng):
    n = N(TEX_LEN)
    out = [0.0] * n
    step = LOOP_LEN / 128
    pattern = [(rng.random() < 0.6, rng.choice((800, 1200, 1600, 2400, 3200, 4000)), rng.choice((0.3, 0.6, 0.9))) for _ in range(128)]
    for i in range(n):
        t = i / SR
        k = int(t / step)
        on, f, gate = pattern[k % 128]
        frac = t / step - k
        out[i] = (0.4 if (f * t) % 1 < 0.5 else -0.4) if on and frac < gate else 0.0
    return svf(out, lambda t: 6000, q=1.0, mode="lp")


def tx_underwater(rng):
    n = N(TEX_LEN)
    out = svf(noise(n, rng), lambda t: 300 + 150 * _gust(t), q=0.6, mode="lp")
    out = [v * 1.5 for v in out]
    for _ in range(int(4 * TEX_LEN)):
        st, f0, a = rng.randrange(n - N(0.2)), rng.uniform(300, 900), rng.uniform(0.2, 0.7)
        ph = 0.0
        for k in range(N(0.15)):
            tt = k / SR
            ph += TAU * f0 * (1 + 2 * tt / 0.15) / SR
            out[st + k] += a * sin(ph) * exp(-tt / 0.04)
    return svf(out, lambda t: 1500, q=0.8, mode="lp")


def tx_oceanwaves(rng):
    n = N(TEX_LEN)
    def wave(t):
        p = (t / 4.0) % 1.0                    # two waves per loop
        return (p / 0.35) ** 2 if p < 0.35 else exp(-(p - 0.35) / 0.25)
    x = svf(noise(n, rng), lambda t: 300 + 3500 * wave(t), q=0.5, mode="lp")
    return [v * (0.15 + 0.85 * wave(i / SR)) for i, v in enumerate(x)]


def tx_crickets(rng):
    n = N(TEX_LEN)
    out = [v * 0.03 for v in svf(noise(n, rng), lambda t: 1200, q=0.8, mode="lp")]
    for f, period, off, a in ((4600, 0.5, 0.0, 1.0), (4350, LOOP_LEN / 13, 0.17, 0.6), (4900, LOOP_LEN / 11, 0.31, 0.4)):
        for i in range(n):
            t = i / SR
            p = ((t + off) % period)
            if p < 0.1:
                pulse = sin(math.pi * ((p * 30) % 1.0)) ** 2
                out[i] += a * 0.3 * pulse * sin(TAU * f * t)
    return fdn(out, 0.25, size=1.5)


FX = {
    # one-shots
    "WhiteRiser": (fx_whiteriser, False, "noise riser: bandpass sweeping up over 8 s, swelling"),
    "Downlifter": (fx_downlifter, False, "noise downlifter: bandpass falling from 12 kHz, fading"),
    "SubDrop": (fx_subdrop, False, "saturated sine dropping to 30 Hz"),
    "BoomImpact": (fx_boomimpact, False, "sub boom with a noise crack and a big tail"),
    "ReverseCymbal": (fx_reversecymbal, False, "reversed-cymbal swell ending on a cut"),
    "LaserZap": (fx_laserzap, False, "saw zapping down from 3 kHz"),
    "SirenRise": (fx_sirenrise, False, "warbling siren rising over 4 s"),
    "TapeStop": (fx_tapestop, False, "a chord slowing to a halt, darkening"),
    "GlitchStutter": (fx_glitchstutter, False, "one bar of chopped tones, noise and repeats at 130 bpm"),
    "ShepardRiser": (fx_shepardriser, False, "endlessly rising octave tones over 8 s"),
    "FMSweep": (fx_fmsweep, False, "FM tone sweeping up with growing index"),
    "MetalHit": (fx_metalhit, False, "inharmonic metal clang"),
    "WaterDrops": (fx_waterdrops, False, "a few water drops (rising pitch blips)"),
    "Thunder": (fx_thunder, False, "rolling thunder: cracks over a long rumble"),
    "Whoosh": (fx_whoosh, False, "noise whoosh sweeping up and back"),
    "BitImpact": (fx_bitimpact, False, "8-bit style hit: square drop and noise, crushed"),
    "SnareRollRiser": (fx_snarerollriser, False, "accelerating snare-like roll rising in pitch"),
    "RadarPing": (fx_radarping, False, "sonar ping with echoes"),
    "Teleport": (fx_teleport, False, "ring-modulated sweep up"),
    "Boing": (fx_boing, False, "springy boing"),
    # loop textures
    "WindLoop": (tx_windloop, True, "gusting wind"),
    "RainLoop": (tx_rainloop, True, "rain: droplets over a hiss bed"),
    "RadioStatic": (tx_radiostatic, True, "radio static with a drifting heterodyne whistle and crackle"),
    "VinylCrackle": (tx_vinylcrackle, True, "record crackle, hiss and rumble"),
    "SpaceDrone": (tx_spacedrone, True, "deep beating drone and noise wash in a long reverb"),
    "MachineHum": (tx_machinehum, True, "mains hum with rattle and a whine"),
    "DataStream": (tx_datastream, True, "computer bleeps in a 128-step pattern"),
    "Underwater": (tx_underwater, True, "muffled underwater rumble with bubbles"),
    "OceanWaves": (tx_oceanwaves, True, "waves rolling in and out, two per loop"),
    "Crickets": (tx_crickets, True, "night crickets"),
}


# ================================================================== output

def finish_oneshot(x):
    x = dc_block(x, 10.0)
    peak = max(abs(v) for v in x) or 1.0
    fo = min(N(0.05), len(x) // 4)
    n = len(x)
    return [v * 0.9 / peak * min(1.0, (n - i) / fo) for i, v in enumerate(x)]


# Textures whose content repeats exactly over the 8 s loop: both sides of the crossfade are the same
# signal, so they get a linear crossfade (equal power would bump the level by up to 3 dB).
PERIODIC = {"MachineHum", "DataStream", "Crickets"}


def finish_texture(x, periodic):
    x = dc_block(x, 10.0)
    ls = N(LOOP_START)
    rms = math.sqrt(sum(v * v for v in x[ls:]) / (len(x) - ls)) or 1.0
    peak = max(abs(v) for v in x) or 1.0
    g = min(0.2 / rms, 0.9 / peak)
    x = [v * g for v in x]
    le, L, X = len(x), len(x) - ls, N(XFADE)
    src = x[:]
    for i in range(le - X, le):
        t = (i - (le - X)) / X
        a, b = (1 - t, t) if periodic else (cos(t * math.pi / 2), sin(t * math.pi / 2))
        x[i] = src[i] * a + src[i - L] * b
    peak = max(abs(v) for v in x)
    if peak > 0.9:                                   # the crossfade can add up above the cap: never clip
        x = [v * 0.9 / peak for v in x]
    return x


def render_one(job):
    name, out_dir = job
    fn, looped, _ = FX[name]
    x = fn(random.Random(seed_for(name, 0)))
    x = finish_texture(x, name in PERIODIC) if looped else finish_oneshot(x)
    fname = f"{name}_S1.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, fname, len(x)


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Fx"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(FX)
    for nme in names:
        if nme not in FX:
            raise SystemExit(f"unknown fx '{nme}' (have: {', '.join(FX)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    with multiprocessing.Pool() as pool:
        results = pool.map(render_one, [(nme, str(out_dir)) for nme in names])

    for name, fname, length in results:
        _, looped, desc = FX[name]
        if looped:
            loop = f"loop_mode=loop_continuous loop_start={N(LOOP_START)} loop_end={length - 1}"
        else:
            loop = "loop_mode=one_shot"
        (out_dir / f"{name}.sfz").write_text(
            f"// {name}: {desc}. Generated by tools/gen_fx.py.\n"
            f"// {'Loop texture' if looped else 'One-shot (rings out fully)'}; play away from C4 to transpose.\n\n"
            f"<group>\n<region> sample={fname} pitch_keycenter=60 lokey=0 hikey=127 offset=0 end={length - 1} {loop}\n")
        print(f"wrote {name}.sfz")


if __name__ == "__main__":
    main()
