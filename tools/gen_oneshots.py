#!/usr/bin/env python3
"""Generate original one-shot samples for wave sequencing (stdlib only, deterministic).

Writes 48 kHz 24-bit mono WAVs plus one .sfz per sound into presets/OneShots/:
  Pitched/  key-tracked, root C4 (MIDI 60, 261.63 Hz)
  Fixed/    pitch_keytrack=0, same sound on every key (percussive steps)

Usage: python3 tools/gen_oneshots.py [output_dir]
"""
import math
import random
import struct
import sys
import wave
from pathlib import Path

SR = 48000
ROOT = 60
F0 = 440.0 * 2 ** ((ROOT - 69) / 12)  # 261.63 Hz
TAU = 2 * math.pi


# ---------------------------------------------------------------- helpers

def n(sec):
    return int(sec * SR)


def onepole_lp(x, cutoff):
    a = math.exp(-TAU * cutoff / SR)
    y, out = 0.0, []
    for s in x:
        y = (1 - a) * s + a * y
        out.append(y)
    return out


def biquad(x, kind, freq, q):
    w = TAU * freq / SR
    c, sn = math.cos(w), math.sin(w)
    al = sn / (2 * q)
    if kind == "bp":
        b0, b1, b2 = al, 0.0, -al
    elif kind == "hp":
        b0, b1, b2 = (1 + c) / 2, -(1 + c), (1 + c) / 2
    else:  # lp
        b0, b1, b2 = (1 - c) / 2, 1 - c, (1 - c) / 2
    a0, a1, a2 = 1 + al, -2 * c, 1 - al
    b0, b1, b2, a1, a2 = b0 / a0, b1 / a0, b2 / a0, a1 / a0, a2 / a0
    x1 = x2 = y1 = y2 = 0.0
    out = []
    for s in x:
        y = b0 * s + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2
        x2, x1, y2, y1 = x1, s, y1, y
        out.append(y)
    return out


def svf_lp_env(x, cutoff_fn, q=0.7):
    """State-variable lowpass with a time-varying cutoff (Hz as a function of seconds)."""
    lo = bp = 0.0
    damp = 1 / q
    out = []
    for i, s in enumerate(x):
        f = 2 * math.sin(math.pi * min(cutoff_fn(i / SR), SR / 6) / SR)
        lo += f * bp
        hi = s - lo - damp * bp
        bp += f * hi
        out.append(lo)
    return out


def noise(length, seed):
    r = random.Random(seed)
    return [r.uniform(-1, 1) for _ in range(length)]


def modal(length, modes, strike=0.0005):
    """Sum of decaying sines: modes = [(freq, amp, decay_sec), ...]."""
    out = [0.0] * length
    for f, a, d in modes:
        if f >= SR / 2:
            continue
        k = TAU * f / SR
        for i in range(length):
            t = i / SR
            out[i] += a * math.sin(k * i) * math.exp(-t / d)
    att = n(strike)
    for i in range(min(att, length)):
        out[i] *= i / att
    return out


def mix(*parts):
    length = max(len(p) for p, _ in parts)
    out = [0.0] * length
    for p, g in parts:
        for i, s in enumerate(p):
            out[i] += g * s
    return out


def finish(x, peak=0.89, fade_in=0.0005, fade_out=0.01):
    # trim trailing silence (-80 dB)
    m = max(abs(s) for s in x) or 1.0
    thresh = m * 1e-4
    end = len(x)
    while end > 1 and abs(x[end - 1]) < thresh:
        end -= 1
    x = x[:end]
    # remove DC
    dc = sum(x) / len(x)
    x = [s - dc for s in x]
    fi, fo = n(fade_in), min(n(fade_out), len(x) // 2)
    for i in range(fi):
        x[i] *= i / fi
    for i in range(fo):
        x[-1 - i] *= i / fo
    m = max(abs(s) for s in x) or 1.0
    return [s * peak / m for s in x]


def write_wav(path, x):
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1)
        w.setsampwidth(3)
        w.setframerate(SR)
        frames = bytearray()
        for s in x:
            v = max(-8388607, min(8388607, int(round(s * 8388607))))
            frames += struct.pack("<i", v)[:3]
        w.writeframes(bytes(frames))


# ---------------------------------------------------------------- pitched

def piano():
    length, B = n(3.0), 0.0004
    out = [0.0] * length
    for p in range(1, 28):
        fp = p * F0 * math.sqrt(1 + B * p * p)
        if fp > 16000:
            break
        amp = 1 / p ** 1.1 * (1 if p % 8 else 0.15)  # hammer at ~1/8 string length
        fast, slow = 0.25 / p ** 0.5, 2.6 / p ** 0.7
        for detune in (-0.8, 0.0, 0.7):  # three strings, cents
            f = fp * 2 ** (detune / 1200)
            k = TAU * f / SR
            ph = random.Random(p * 7 + int(detune * 10)).uniform(0, TAU)
            for i in range(length):
                t = i / SR
                env = 0.7 * math.exp(-t / fast) + 0.3 * math.exp(-t / slow)
                out[i] += amp * env * math.sin(k * i + ph)
    thump = biquad(noise(n(0.03), 1), "bp", 1200, 0.8)
    thump = [s * math.exp(-i / n(0.005)) for i, s in enumerate(thump)]
    return mix((out, 1.0), (thump, 0.6))


def karplus(length, decay, bright, seed):
    period = SR / F0
    N = int(period)
    frac = period - N
    buf = onepole_lp(noise(N, seed), 2000 + 14000 * bright)
    out = []
    prev = 0.0
    idx = 0
    for _ in range(length):
        a, b = buf[idx % N], buf[(idx + 1) % N]
        s = a + (b - a) * frac
        y = decay * (bright * s + (1 - bright) * 0.5 * (s + prev))
        prev = s
        buf[idx % N] = y
        out.append(s)
        idx += 1
    return out


def pluck_bright():
    return karplus(n(2.0), 0.9985, 0.85, 11)


def pluck_soft():
    return onepole_lp(karplus(n(2.0), 0.997, 0.25, 12), 3500)


def fm(length, ratio, index, idx_decay, amp_decay, fb_ratio=1.0, attack=0.002):
    out = []
    kc, km = TAU * F0 * fb_ratio / SR, TAU * F0 * ratio / SR
    for i in range(length):
        t = i / SR
        idx = index * math.exp(-t / idx_decay)
        env = math.exp(-t / amp_decay) * min(1.0, t / attack)
        out.append(env * math.sin(kc * i + idx * math.sin(km * i)))
    return out


def fm_bell():
    return mix((fm(n(3.5), 3.5, 5.0, 0.8, 1.4), 1.0), (fm(n(3.5), 1.41, 2.0, 0.4, 0.9, fb_ratio=2.0), 0.35))


def fm_epiano():
    body = fm(n(2.5), 1.0, 1.6, 0.5, 1.2)
    tine = fm(n(0.4), 14.0, 1.2, 0.03, 0.08, fb_ratio=1.0)
    return mix((body, 1.0), (tine, 0.5))


def marimba():
    return modal(n(1.6), [(F0, 1.0, 0.45), (F0 * 4.0, 0.35, 0.09), (F0 * 9.9, 0.12, 0.025),
                          (F0 * 2.0, 0.08, 0.2)], strike=0.0015)


def glass():
    ratios = [(1.0, 1.0, 1.6), (2.32, 0.5, 1.1), (4.25, 0.35, 0.7), (6.63, 0.2, 0.45), (9.38, 0.12, 0.3)]
    return modal(n(3.0), [(F0 * r, a, d) for r, a, d in ratios])


def organ_perc():
    length = n(1.2)
    out = []
    drawbars = [(1, 1.0), (2, 0.8), (3, 0.5), (4, 0.3), (8, 0.15)]
    for i in range(length):
        t = i / SR
        s = sum(a * math.sin(TAU * F0 * h * t) for h, a in drawbars)
        s += 0.8 * math.sin(TAU * F0 * 3 * t) * math.exp(-t / 0.15)  # 3rd-harmonic percussion
        rel = 1.0 if t < 0.9 else max(0.0, 1 - (t - 0.9) / 0.3)
        out.append(s * min(1.0, t / 0.004) * rel)
    return out


def saw(length, f, detune_cents=0.0, seed=0):
    ph = random.Random(seed).random()
    inc = f * 2 ** (detune_cents / 1200) / SR
    out = []
    for _ in range(length):
        out.append(2 * ph - 1)
        ph = (ph + inc) % 1.0
    return out


def brass_stab():
    length = n(0.9)
    raw = mix((saw(length, F0, -7, 1), 0.5), (saw(length, F0, 7, 2), 0.5), (saw(length, F0 / 2, 0, 3), 0.3))
    filt = svf_lp_env(raw, lambda t: 300 + 5000 * math.exp(-t / 0.12) * min(1, t / 0.02), q=1.2)
    return [s * min(1, i / n(0.01)) * math.exp(-i / n(0.5)) for i, s in enumerate(filt)]


def formant_ah():
    length = n(1.2)
    src = saw(length, F0, 0, 4)
    vib = [1 + 0.004 * math.sin(TAU * 5.5 * i / SR) for i in range(length)]
    src = [s * v for s, v in zip(src, vib)]
    out = mix((biquad(src, "bp", 800, 6), 1.0), (biquad(src, "bp", 1150, 7), 0.6),
              (biquad(src, "bp", 2900, 9), 0.25))
    return [s * min(1, i / n(0.04)) * math.exp(-i / n(0.7)) for i, s in enumerate(out)]


# ---------------------------------------------------------------- fixed

def click():
    x = [0.0] * n(0.02)
    x[0], x[1] = 1.0, -0.6
    return mix((biquad(x, "hp", 2000, 0.7), 1.0), (biquad(x, "bp", 3200, 12), 6.0))


def wood_tick():
    m = modal(n(0.15), [(1850, 1.0, 0.018), (3400, 0.5, 0.01), (5200, 0.25, 0.006)], strike=0.0002)
    nz = biquad(noise(n(0.004), 3), "bp", 2500, 1.0)
    return mix((m, 1.0), (nz, 0.4))


def kick():
    length = n(0.6)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        f = 45 + 110 * math.exp(-t / 0.04)
        ph += TAU * f / SR
        out.append(math.sin(ph) * math.exp(-t / 0.22))
    clk = biquad(noise(n(0.003), 5), "hp", 3000, 0.7)
    return mix((out, 1.0), (clk, 0.3))


def tom():
    length = n(0.7)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        f = 120 + 60 * math.exp(-t / 0.06)
        ph += TAU * f / SR
        out.append((math.sin(ph) + 0.25 * math.sin(1.6 * ph)) * math.exp(-t / 0.25))
    return out


def snare():
    length = n(0.4)
    body = modal(length, [(185, 1.0, 0.07), (330, 0.6, 0.05)], strike=0.0003)
    wires = biquad(noise(length, 6), "hp", 1800, 0.7)
    wires = [s * math.exp(-i / n(0.11)) for i, s in enumerate(wires)]
    return mix((body, 0.7), (wires, 0.8))


def metallic_noise(length, seed):
    """Six detuned square oscillators at inharmonic ratios, the classic analogue cymbal source."""
    freqs = [205.3, 304.4, 369.6, 522.7, 540.0, 800.0]
    phs = [random.Random(seed + k).random() for k in range(6)]
    out = []
    for i in range(length):
        s = 0.0
        for k, f in enumerate(freqs):
            s += 1.0 if ((phs[k] + f * i / SR) % 1.0) < 0.5 else -1.0
        out.append(s / 6)
    return biquad(biquad(out, "bp", 9000, 1.2), "hp", 6000, 0.7)


def hat_closed():
    x = metallic_noise(n(0.12), 20)
    return [s * math.exp(-i / n(0.025)) for i, s in enumerate(x)]


def hat_open():
    x = metallic_noise(n(0.9), 30)
    return [s * math.exp(-i / n(0.28)) for i, s in enumerate(x)]


def metal_hit():
    ratios = [(1.0, 1.0, 0.9), (1.59, 0.8, 0.7), (2.14, 0.6, 0.5), (2.65, 0.5, 0.45), (3.42, 0.4, 0.3),
              (4.11, 0.3, 0.25), (5.33, 0.2, 0.15)]
    return modal(n(1.6), [(420 * r, a, d) for r, a, d in ratios], strike=0.0002)


def noise_breath():
    length = n(0.8)
    x = biquad(noise(length, 40), "bp", 1400, 1.5)
    return [s * math.sin(math.pi * min(1, i / length)) ** 1.5 for i, s in enumerate(x)]


def zap():
    length = n(0.25)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        f = 80 + 3000 * math.exp(-t / 0.025)
        ph += TAU * f / SR
        out.append((1 if math.sin(ph) >= 0 else -1) * math.exp(-t / 0.08))
    return onepole_lp(out, 6000)


# ---------------------------------------------------------------- pitched, set 2

def env_ar(length, attack, decay):
    return [min(1.0, i / max(1, n(attack))) * math.exp(-i / n(decay)) for i in range(length)]


def additive(length, partials, attack=0.002):
    """Decaying partials at multiples of F0: [(ratio, amp, decay_sec), ...] with a shared attack."""
    return modal(length, [(F0 * r, a, d) for r, a, d in partials], strike=attack)


def harp():
    return onepole_lp(karplus(n(2.5), 0.9992, 0.55, 51), 7000)


def koto():
    x = karplus(n(1.8), 0.998, 0.95, 52)
    return mix((x, 1.0), (biquad(x, "bp", 2400, 2.0), 0.8))


def buzz_string():
    # a plucked string over a buzzing bridge: soft clipping of the bright pluck
    x = karplus(n(2.2), 0.9988, 0.9, 53)
    return [math.tanh(3.0 * s) * 0.6 + 0.4 * s for s in x]


def steel_pan():
    return additive(n(2.0), [(1.0, 1.0, 0.9), (2.0, 0.6, 0.5), (3.0, 0.2, 0.3), (4.02, 0.35, 0.25), (5.1, 0.1, 0.15)], 0.001)


def kalimba():
    body = additive(n(1.5), [(1.0, 1.0, 0.6), (5.4, 0.25, 0.05), (11.2, 0.12, 0.02)], 0.0008)
    knock = biquad(noise(n(0.01), 54), "bp", 900, 2.0)
    return mix((body, 1.0), (knock, 0.3))


def vibes():
    length = n(3.0)
    x = additive(length, [(1.0, 1.0, 1.6), (4.0, 0.3, 0.4), (10.0, 0.08, 0.1)], 0.001)
    return [s * (1 - 0.25 * (0.5 + 0.5 * math.sin(TAU * 5.0 * i / SR))) for i, s in enumerate(x)]  # motor tremolo


def celesta():
    return additive(n(1.6), [(1.0, 1.0, 0.7), (2.0, 0.3, 0.3), (3.0, 0.15, 0.15), (4.0, 0.2, 0.1), (6.9, 0.06, 0.05)], 0.0005)


def tubular():
    return additive(n(4.0), [(1.0, 0.5, 2.4), (2.76, 1.0, 1.8), (5.40, 0.6, 1.2), (8.93, 0.35, 0.8), (13.3, 0.15, 0.4)], 0.0005)


def xylo():
    return additive(n(0.8), [(1.0, 1.0, 0.18), (3.0, 0.45, 0.06), (6.0, 0.15, 0.02)], 0.0005)


def music_box():
    return additive(n(2.0), [(1.0, 1.0, 0.9), (2.0, 0.15, 0.4), (5.95, 0.3, 0.12), (9.8, 0.1, 0.04)], 0.0003)


def clavi():
    x = karplus(n(0.9), 0.996, 0.98, 55)
    x = biquad(x, "hp", 400, 0.7)
    return [s * math.exp(-i / n(0.35)) for i, s in enumerate(x)]


def harpsi():
    a = karplus(n(1.5), 0.9985, 0.97, 56)
    b = karplus(n(1.5), 0.9985, 0.97, 57)
    return mix((a, 0.7), (biquad(b, "hp", 1200, 0.7), 0.6))


def pluck_bass():
    x = onepole_lp(karplus(n(1.4), 0.998, 0.5, 58), 1800)
    return [s * math.exp(-i / n(0.7)) for i, s in enumerate(x)]  # pitched an octave down when played at C3


def acid_blip():
    length = n(0.5)
    raw = saw(length, F0, 0, 59)
    f = svf_lp_env(raw, lambda t: 200 + 4500 * math.exp(-t / 0.07), q=6.0)
    return [math.tanh(1.5 * s) * math.exp(-i / n(0.25)) for i, s in enumerate(f)]


def sub_drop():
    length = n(1.2)
    e = env_ar(length, 0.005, 0.6)
    return [math.sin(TAU * F0 / 2 * i / SR) * e[i] for i in range(length)]   # an octave under the root


def square_stab():
    length = n(0.7)
    sq = [1.0 if ((F0 * i / SR) % 1.0) < 0.5 else -1.0 for i in range(length)]
    sq2 = [1.0 if ((F0 * 2 ** (10 / 1200) * i / SR) % 1.0) < 0.3 else -1.0 for i in range(length)]
    raw = mix((sq, 0.5), (sq2, 0.4))
    f = svf_lp_env(raw, lambda t: 500 + 6000 * math.exp(-t / 0.15), q=1.0)
    return [s * min(1, i / n(0.003)) * math.exp(-i / n(0.35)) for i, s in enumerate(f)]


def sync_stab():
    length = n(0.6)
    out, master, slave = [], 0.0, 0.0
    for i in range(length):
        t = i / SR
        ratio = 1.5 + 3.5 * math.exp(-t / 0.12)   # the swept hard-sync formant
        master += F0 / SR
        slave += F0 * ratio / SR
        if master >= 1.0:
            master -= 1.0
            slave = master * ratio
        out.append((2 * (slave % 1.0) - 1) * min(1, t / 0.002) * math.exp(-t / 0.3))
    return onepole_lp(out, 9000)


def vowel(length, formants, seed, vib=0.005):
    src = saw(length, F0, 0, seed)
    src = [s * (1 + vib * math.sin(TAU * 5.2 * i / SR)) for i, s in enumerate(src)]
    return mix(*[(biquad(src, "bp", f, q), a) for f, q, a in formants])


def choir_oo():
    x = vowel(n(1.6), [(350, 6, 1.0), (700, 8, 0.4), (2600, 10, 0.08)], 60)
    return [s * min(1, i / n(0.12)) * math.exp(-i / n(1.0)) for i, s in enumerate(x)]


def formant_ee():
    x = vowel(n(1.0), [(280, 6, 1.0), (2250, 10, 0.5), (3000, 12, 0.3)], 61)
    return [s * min(1, i / n(0.03)) * math.exp(-i / n(0.55)) for i, s in enumerate(x)]


def organ_full():
    length = n(1.0)
    bars = [(0.5, 0.8), (1, 1.0), (1.5, 0.6), (2, 0.7), (3, 0.4), (4, 0.4), (6, 0.2), (8, 0.25)]
    out = []
    for i in range(length):
        t = i / SR
        s = sum(a * math.sin(TAU * F0 * h * t) for h, a in bars)
        out.append(s * min(1, t / 0.005) * (1.0 if t < 0.8 else max(0.0, 1 - (t - 0.8) / 0.2)))
    return out


def fm_tine():
    return mix((fm(n(2.2), 1.0, 0.8, 0.6, 1.0), 1.0), (fm(n(0.6), 7.0, 2.5, 0.02, 0.15), 0.4))


def fm_glock():
    return fm(n(2.0), 3.47, 3.0, 0.15, 0.7, attack=0.0005)


def fm_bass():
    return [s * 1.0 for s in fm(n(0.8), 0.5, 4.0, 0.08, 0.4, attack=0.001)]


def pizz():
    x = onepole_lp(karplus(n(0.8), 0.996, 0.6, 62), 4000)
    return mix((x, 1.0), (biquad(x, "bp", 1100, 1.5), 0.6))


def chime_cluster():
    parts = [(additive(n(2.5), [(r, 1.0, 1.2), (r * 2.76, 0.3, 0.5)], 0.0005), a)
             for r, a in ((1.0, 1.0), (1.5, 0.6), (2.0, 0.4), (2.997, 0.25))]
    return mix(*parts)


def pad_swell():
    length = n(2.0)
    raw = mix((saw(length, F0, -9, 63), 0.4), (saw(length, F0, 0, 64), 0.4), (saw(length, F0, 11, 65), 0.4))
    f = svf_lp_env(raw, lambda t: 400 + 2500 * min(1.0, t / 1.2), q=0.9)
    return [s * math.sin(math.pi * 0.5 * min(1, i / n(0.8))) * (1.0 if i < n(1.6) else max(0.0, 1 - (i - n(1.6)) / n(0.4)))
            for i, s in enumerate(f)]


def bowl():
    return additive(n(4.5), [(1.0, 1.0, 3.0), (1.008, 0.8, 3.0), (2.71, 0.5, 1.8), (5.12, 0.25, 1.0), (8.3, 0.1, 0.5)], 0.003)


# ---------------------------------------------------------------- fixed, set 2

def decay(x, sec):
    return [s * math.exp(-i / n(sec)) for i, s in enumerate(x)]


def sweep(length, f_end, f_add, tau, amp_tau, shape=math.sin):
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (f_end + f_add * math.exp(-t / tau)) / SR
        out.append(shape(ph) * math.exp(-t / amp_tau))
    return out


def kick_tight():
    return mix((sweep(n(0.3), 60, 180, 0.02, 0.09), 1.0), (biquad(noise(n(0.002), 70), "hp", 4000, 0.7), 0.4))


def kick_boom():
    return sweep(n(1.4), 42, 90, 0.05, 0.55)


def kick_drive():
    return [math.tanh(4 * s) for s in sweep(n(0.5), 50, 150, 0.03, 0.18)]


def snare_tight():
    body = modal(n(0.25), [(230, 1.0, 0.04), (420, 0.5, 0.03)], strike=0.0002)
    wires = decay(biquad(noise(n(0.25), 71), "hp", 3000, 0.7), 0.06)
    return mix((body, 0.6), (wires, 0.9))


def snare_fat():
    body = sweep(n(0.5), 160, 80, 0.02, 0.09)
    wires = decay(biquad(noise(n(0.5), 72), "bp", 3500, 0.6), 0.18)
    return mix((body, 0.8), (wires, 0.9))


def rim():
    m = modal(n(0.08), [(1700, 1.0, 0.012), (520, 0.6, 0.02)], strike=0.0001)
    return mix((m, 1.0), (biquad(noise(n(0.003), 73), "hp", 5000, 0.7), 0.5))


def clap():
    length = n(0.5)
    nz = biquad(noise(length, 74), "bp", 1200, 1.2)
    out = []
    for i, s in enumerate(nz):
        t = i / SR
        bursts = sum(math.exp(-(t - o) / 0.007) for o in (0.0, 0.011, 0.023) if t >= o)
        out.append(s * (bursts + 0.6 * (math.exp(-(t - 0.03) / 0.15) if t >= 0.03 else 0)))
    return out


def snap():
    return decay(biquad(noise(n(0.12), 75), "bp", 2200, 2.5), 0.02)


def tom_low():
    return sweep(n(0.9), 80, 45, 0.08, 0.32)


def tom_high():
    return sweep(n(0.5), 200, 80, 0.05, 0.18)


def conga():
    return mix((modal(n(0.5), [(330, 1.0, 0.15), (520, 0.3, 0.05)], strike=0.0005), 1.0),
               (decay(biquad(noise(n(0.02), 76), "bp", 1500, 1.0), 0.004), 0.4))


def bongo():
    return modal(n(0.3), [(520, 1.0, 0.07), (870, 0.4, 0.03)], strike=0.0003)


def cowbell():
    length = n(0.5)
    sq = [((1.0 if (540 * i / SR) % 1 < 0.5 else -1.0) + (1.0 if (800 * i / SR) % 1 < 0.5 else -1.0)) * 0.5
          for i in range(length)]
    return decay(biquad(sq, "bp", 2000, 1.5), 0.09)


def clave():
    return modal(n(0.15), [(2500, 1.0, 0.03)], strike=0.0001)


def shaker():
    length = n(0.18)
    x = biquad(noise(length, 77), "hp", 5000, 0.7)
    return [s * math.sin(math.pi * i / length) ** 2 for i, s in enumerate(x)]


def tambourine():
    jingles = metallic_noise(n(0.4), 78)
    return mix((decay(jingles, 0.1), 1.0), (decay(biquad(noise(n(0.4), 79), "hp", 7000, 0.7), 0.06), 0.6))


def crash():
    x = mix((metallic_noise(n(2.5), 80), 1.0), (biquad(noise(n(2.5), 81), "hp", 4000, 0.7), 0.7))
    return decay(x, 0.8)


def ride():
    bell = modal(n(2.0), [(3100, 0.4, 0.8), (4700, 0.3, 0.6)], strike=0.0002)
    return mix((decay(metallic_noise(n(2.0), 82), 0.7), 0.8), (bell, 0.5))


def hat_pedal():
    return decay(metallic_noise(n(0.08), 83), 0.012)


def bit_glitch():
    r = random.Random(84)
    out, hold, v = [], 0, 0.0
    for i in range(n(0.18)):
        if hold <= 0:
            v, hold = r.choice((-1.0, -0.5, 0.5, 1.0)), r.randint(20, 300)
        hold -= 1
        out.append(v * math.exp(-i / n(0.07)))
    return out


def laser():
    return sweep(n(0.35), 200, 4000, 0.06, 0.12, shape=lambda p: 1.0 if math.sin(p) >= 0 else -1.0)


def riser_blip():
    length = n(0.2)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (600 + 2400 * t / 0.2) / SR
        out.append(math.sin(ph) * math.exp(-t / 0.08))
    return out


def impact():
    thud = sweep(n(1.5), 35, 60, 0.1, 0.5)
    rumble = decay(onepole_lp(noise(n(1.5), 85), 400), 0.4)
    crack = decay(biquad(noise(n(0.1), 86), "hp", 2500, 0.7), 0.02)
    return mix((thud, 1.0), (rumble, 2.0), (crack, 0.5))


def reverse_swell():
    x = biquad(noise(n(1.0), 87), "bp", 2500, 0.8)
    length = len(x)
    return [s * (i / length) ** 3 for i, s in enumerate(x)]


def water_drop():
    length = n(0.15)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (900 + 1600 * (1 - math.exp(-t / 0.02))) / SR
        out.append(math.sin(ph) * math.exp(-t / 0.035))
    return out


def tick_hi():
    return decay(biquad(noise(n(0.03), 88), "bp", 8000, 4.0), 0.004)


def gong():
    ratios = [(1.0, 1.0, 3.0), (1.48, 0.7, 2.5), (1.97, 0.5, 2.2), (2.53, 0.6, 1.8), (3.18, 0.4, 1.3), (4.07, 0.3, 1.0)]
    return modal(n(4.0), [(110 * r, a, d) for r, a, d in ratios], strike=0.01)


# ---------------------------------------------------------------- pitched, set 3

def banjo():
    x = karplus(n(1.2), 0.997, 0.97, 101)
    return mix((biquad(x, "hp", 300, 0.7), 1.0), (biquad(x, "bp", 2800, 3.0), 0.7))


def sitar():
    # a bright pluck with a buzzing, sweeping jawari resonance
    x = karplus(n(2.5), 0.9993, 0.92, 102)
    buzz = [math.tanh(5.0 * s) for s in x]
    out = svf_lp_env(buzz, lambda t: 1500 + 4000 * (0.5 + 0.5 * math.sin(TAU * 1.3 * t)), q=3.0)
    return mix((x, 0.6), (out, 0.5))


def dulcimer():
    a = karplus(n(2.5), 0.9992, 0.8, 103)
    b = karplus(n(2.5), 0.9991, 0.8, 104)
    return mix((a, 0.6), (b, 0.6), (modal(n(0.05), [(F0 * 6.0, 0.3, 0.01)]), 1.0))


def gamelan():
    return additive(n(3.5), [(1.0, 1.0, 2.2), (1.007, 0.7, 2.2), (2.41, 0.5, 1.0), (3.86, 0.3, 0.6), (5.93, 0.15, 0.3)], 0.0008)


def bottle():
    length = n(1.4)
    tone = [math.sin(TAU * F0 * i / SR) + 0.08 * math.sin(TAU * 2 * F0 * i / SR) for i in range(length)]
    air = biquad(noise(length, 105), "bp", F0, 8.0)
    e = [min(1, i / n(0.08)) * (1.0 if i < n(1.0) else max(0.0, 1 - (i - n(1.0)) / n(0.4))) for i in range(length)]
    return [(0.8 * t + 1.5 * a) * v for t, a, v in zip(tone, air, e)]


def pipe_flute():
    length = n(1.3)
    out = []
    for i in range(length):
        t = i / SR
        vib = 1 + 0.003 * math.sin(TAU * 5.0 * t) * min(1, t / 0.4)
        s = sum(a * math.sin(TAU * F0 * h * vib * t) for h, a in ((1, 1.0), (3, 0.25), (5, 0.08)))
        out.append(s)
    chiff = decay(biquad(noise(length, 106), "bp", 2 * F0, 3.0), 0.04)
    e = [min(1, i / n(0.05)) * (1.0 if i < n(1.0) else max(0.0, 1 - (i - n(1.0)) / n(0.3))) for i in range(length)]
    return [(s + 0.6 * c) * v for s, c, v in zip(out, chiff, e)]


def choir_aa():
    x = vowel(n(1.8), [(730, 6, 1.0), (1090, 8, 0.5), (2440, 10, 0.2)], 107)
    return [s * min(1, i / n(0.15)) * math.exp(-i / n(1.2)) for i, s in enumerate(x)]


def reed_horn():
    length = n(1.0)
    sq = [1.0 if ((F0 * i / SR) % 1.0) < 0.2 else -0.25 for i in range(length)]
    f = svf_lp_env(sq, lambda t: 600 + 2400 * min(1, t / 0.06) * (0.7 + 0.3 * math.exp(-t / 0.3)), q=1.5)
    return [math.tanh(1.5 * s) * min(1, i / n(0.03)) * (1.0 if i < n(0.8) else max(0.0, 1 - (i - n(0.8)) / n(0.2)))
            for i, s in enumerate(f)]


def fm_metal():
    return mix((fm(n(2.5), 1.414, 6.0, 0.3, 1.1), 1.0), (fm(n(2.5), 2.76, 3.0, 0.1, 0.5, fb_ratio=3.0), 0.3))


def wobble_pluck():
    length = n(0.9)
    raw = mix((saw(length, F0, -6, 108), 0.5), (saw(length, F0, 6, 109), 0.5))
    f = svf_lp_env(raw, lambda t: 300 + 3000 * math.exp(-t / 0.3) * (0.5 + 0.5 * math.cos(TAU * 8.0 * t)), q=4.0)
    return [s * math.exp(-i / n(0.4)) for i, s in enumerate(f)]


# ---------------------------------------------------------------- fixed, set 3

def woodblock():
    return modal(n(0.2), [(1100, 1.0, 0.04), (2650, 0.4, 0.015)], strike=0.0001)


def triangle_hit():
    return modal(n(2.5), [(1210 * r, a, d) for r, a, d in ((1.0, 1.0, 1.2), (2.72, 0.6, 0.9), (4.95, 0.4, 0.7), (7.3, 0.25, 0.5))],
                 strike=0.0001)


def cabasa():
    length = n(0.15)
    x = biquad(noise(length, 110), "hp", 6500, 0.7)
    return [s * min(1, i / n(0.02)) * math.exp(-i / n(0.04)) for i, s in enumerate(x)]


def guiro():
    length = n(0.4)
    x = biquad(noise(length, 111), "bp", 3000, 1.5)
    return [s * (0.5 + 0.5 * math.sin(TAU * 45 * i / SR)) ** 4 * math.sin(math.pi * i / length) for i, s in enumerate(x)]


def timbale():
    shell = modal(n(0.6), [(390, 1.0, 0.2), (720, 0.5, 0.15), (1240, 0.3, 0.08)], strike=0.0002)
    return mix((shell, 1.0), (decay(biquad(noise(n(0.05), 112), "bp", 4000, 1.0), 0.01), 0.4))


def tabla():
    length = n(0.6)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (300 + 80 * (1 - math.exp(-t / 0.05))) / SR   # the heel bends the pitch up
        out.append((math.sin(ph) + 0.4 * math.sin(2 * ph) + 0.2 * math.sin(3 * ph)) * math.exp(-t / 0.18))
    return out


def taiko():
    body = sweep(n(1.8), 55, 40, 0.06, 0.6)
    skin = decay(onepole_lp(noise(n(1.0), 113), 900), 0.12)
    return mix((body, 1.0), (skin, 1.5))


def spring_boing():
    length = n(0.9)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (220 + 180 * math.sin(TAU * 9.0 * t) * math.exp(-t / 0.3)) / SR
        out.append(math.sin(ph) * math.exp(-t / 0.3))
    return out


def static_burst():
    r = random.Random(114)
    x = [r.uniform(-1, 1) if r.random() < 0.08 else 0.0 for _ in range(n(0.4))]
    return decay(mix((biquad(x, "bp", 2500, 0.8), 1.0), (biquad(noise(n(0.4), 115), "hp", 3000, 0.7), 0.3)), 0.15)


def pitch_drop():
    length = n(0.6)
    out, ph = [], 0.0
    for i in range(length):
        t = i / SR
        ph += TAU * (1800 * math.exp(-t / 0.12) + 60) / SR
        out.append(math.tanh(2 * math.sin(ph)) * math.exp(-t / 0.25))
    return out


# ---------------------------------------------------------------- pitched, set 4

def glide_osc(length, f_fn, shape=math.sin):
    """An oscillator whose frequency follows f_fn(t) (Hz), shape takes the phase in radians."""
    out, ph = [], 0.0
    for i in range(length):
        ph += TAU * f_fn(i / SR) / SR
        out.append(shape(ph))
    return out


def pulse_wave(length, f, duty_fn, seed=0):
    ph = random.Random(seed).random()
    out = []
    for i in range(length):
        out.append(1.0 if ph < duty_fn(i / SR) else -1.0)
        ph = (ph + f / SR) % 1.0
    return out


def sustain_env(length, attack, release):
    """Attack, hold, then a linear release over the last `release` seconds."""
    rel = n(release)
    return [min(1.0, i / max(1, n(attack))) * min(1.0, (length - i) / rel) for i in range(length)]


def mbira():
    body = additive(n(1.8), [(1.0, 1.0, 0.8), (5.9, 0.2, 0.06), (12.1, 0.08, 0.02)], 0.0008)
    follow = onepole_lp([abs(s) for s in body], 30)
    rattle = biquad(noise(len(body), 201), "bp", 3200, 2.0)    # bottle caps buzzing on the board
    return mix((body, 1.0), ([r * f for r, f in zip(rattle, follow)], 1.2))


def zither():
    a = karplus(n(2.8), 0.9994, 0.75, 202)
    b = karplus(n(2.8), 0.9993, 0.7, 203)
    return mix((a, 0.6), (b, 0.5), (biquad(a, "bp", 1800, 1.5), 0.4))


def hang_drum():
    ding = additive(n(3.0), [(1.0, 1.0, 1.6), (2.0, 0.45, 1.1), (3.0, 0.3, 0.7), (4.98, 0.06, 0.3)], 0.004)
    thump = decay(onepole_lp(noise(n(0.05), 204), 300), 0.012)
    return mix((ding, 1.0), (thump, 0.8))


def ocarina():
    length = n(1.3)
    tone = glide_osc(length, lambda t: F0 * (1 + 0.004 * math.sin(TAU * 5.5 * t) * min(1, t / 0.3)))
    tone = [s + 0.05 * math.sin(3 * math.asin(max(-1, min(1, s)))) for s in tone]
    air = biquad(noise(length, 205), "bp", 2 * F0, 5.0)
    e = sustain_env(length, 0.05, 0.3)
    return [(t + 0.5 * a) * v for t, a, v in zip(tone, air, e)]


def accordion():
    length = n(1.4)
    reeds = mix((saw(length, F0, -6, 206), 0.4), (saw(length, F0, 6, 207), 0.4), (saw(length, 2 * F0, 2, 208), 0.25))
    x = mix((onepole_lp(reeds, 3000), 1.0), (biquad(reeds, "bp", 1500, 1.0), 0.5))
    e = sustain_env(length, 0.05, 0.25)
    return [s * v for s, v in zip(x, e)]


def harmonica():
    length = n(1.2)
    raw = glide_osc(length, lambda t: F0 * 2 ** (-30 * math.exp(-t / 0.06) / 1200),
                    shape=lambda p: 1.0 if (p / TAU) % 1.0 < 0.3 else -0.43)   # a scooped-in reed
    x = mix((biquad(raw, "bp", 1000, 1.5), 1.0), (onepole_lp(raw, 2500), 0.4))
    e = sustain_env(length, 0.03, 0.25)
    return [s * v * (1 - 0.2 * (0.5 + 0.5 * math.sin(TAU * 6.0 * i / SR))) for i, (s, v) in enumerate(zip(x, e))]


def clarinet():
    length = n(1.3)
    parts = ((1, 1.0), (3, 0.55), (5, 0.3), (7, 0.15), (9, 0.08), (2, 0.04))
    out = []
    for i in range(length):
        t = i / SR
        vib = 1 + 0.002 * math.sin(TAU * 5.0 * t) * min(1, t / 0.5)
        out.append(sum(a * math.sin(TAU * F0 * h * vib * t) for h, a in parts))
    breath = biquad(noise(length, 209), "bp", 3 * F0, 2.0)
    e = sustain_env(length, 0.04, 0.25)
    return [(s + 0.15 * b) * v for s, b, v in zip(out, breath, e)]


def muted_guitar():
    x = onepole_lp(karplus(n(0.5), 0.99, 0.5, 210), 2200)
    return decay(x, 0.12)


def ep_bark():
    body = fm(n(2.2), 1.0, 3.0, 0.25, 1.0)
    tine = fm(n(0.3), 14.0, 1.5, 0.02, 0.06)
    return [math.tanh(2.5 * s) for s in mix((body, 1.0), (tine, 0.5))]


def reed_piano():
    body = fm(n(2.2), 1.0, 2.5, 0.25, 1.0)
    bias = math.tanh(0.3)
    x = [math.tanh(2 * s + 0.3) - bias for s in body]   # asymmetric reed: even harmonics
    return [s * (1 - 0.15 * (0.5 + 0.5 * math.sin(TAU * 5.5 * i / SR))) for i, s in enumerate(x)]


def crystal_pluck():
    return mix((fm(n(1.5), 7.0, 3.0, 0.05, 0.6, attack=0.0005), 0.7), (fm(n(1.5), 2.0, 0.5, 0.3, 0.8), 0.6))


def fm_brass():
    length = n(1.0)
    kc = TAU * F0 / SR
    out = []
    for i in range(length):
        t = i / SR
        idx = 0.5 + 3.0 * (1 - math.exp(-t / 0.05)) * (0.6 + 0.4 * math.exp(-t / 0.4))
        env = min(1.0, t / 0.04) * (0.75 + 0.25 * math.exp(-t / 0.2))
        out.append(env * math.sin(kc * i + idx * math.sin(kc * i)))
    e = sustain_env(length, 0.001, 0.2)
    return [s * v for s, v in zip(out, e)]


def saw_stab():
    length = n(0.8)
    raw = mix(*[(saw(length, F0, c, 211 + k), 0.3) for k, c in enumerate((-15, -7, 0, 7, 15))])
    f = svf_lp_env(raw, lambda t: 1200 + 7000 * math.exp(-t / 0.1), q=1.0)
    return [s * min(1, i / n(0.003)) * math.exp(-i / n(0.35)) for i, s in enumerate(f)]


def pwm_swell():
    length = n(2.0)
    raw = mix((pulse_wave(length, F0, lambda t: 0.5 + 0.38 * math.sin(TAU * 0.8 * t), 216), 0.5),
              (pulse_wave(length, F0 * 2 ** (8 / 1200), lambda t: 0.5 + 0.38 * math.sin(TAU * 0.6 * t + 1.0), 217), 0.5))
    f = svf_lp_env(raw, lambda t: 800 + 2000 * min(1.0, t / 0.9), q=0.9)
    e = sustain_env(length, 0.6, 0.4)
    return [s * v for s, v in zip(f, e)]


def chip_pluck():
    length = n(0.5)
    duties = (0.125, 0.25, 0.5)
    raw = pulse_wave(length, F0, lambda t: duties[min(2, int(t / 0.03))], 218)
    out = []
    for i, s in enumerate(raw):
        vol = math.floor(15 * math.exp(-i / n(0.18))) / 15   # 4-bit volume steps
        out.append(s * vol)
    return out


def toy_piano():
    rods = additive(n(1.6), [(1.0, 1.0, 0.7), (6.27, 0.35, 0.12), (17.55, 0.1, 0.03)], 0.0003)
    knock = decay(biquad(noise(n(0.01), 219), "bp", 1800, 2.0), 0.003)
    return mix((rods, 1.0), (knock, 0.4))


def crotale():
    return additive(n(4.0), [(1.0, 1.0, 3.0), (4.1, 0.4, 1.2), (8.3, 0.2, 0.5), (12.6, 0.06, 0.2)], 0.0002)


def vocal_hum():
    x = vowel(n(1.6), [(250, 5, 1.0), (900, 6, 0.08), (2200, 10, 0.04)], 220)
    x = onepole_lp(x, 1400)
    return [s * min(1, i / n(0.1)) * math.exp(-i / n(1.1)) for i, s in enumerate(x)]


def harmonium():
    length = n(1.5)
    reeds = mix((saw(length, F0, -3, 221), 0.4), (saw(length, F0, 4, 222), 0.4), (saw(length, 2 * F0, 0, 223), 0.3),
                (saw(length, F0 / 2, 0, 224), 0.2))
    x = onepole_lp(onepole_lp(reeds, 2500), 4000)
    e = sustain_env(length, 0.08, 0.3)
    return [s * v * (1 + 0.06 * math.sin(TAU * 0.7 * i / SR)) for i, (s, v) in enumerate(zip(x, e))]   # bellows


def balafon():
    body = modal(n(1.4), [(F0, 1.0, 0.35), (F0 * 3.9, 0.3, 0.08), (F0 * 9.2, 0.1, 0.02)], strike=0.001)
    buzz = biquad([math.tanh(6 * s) for s in biquad(body, "bp", F0, 2.0)], "hp", 1500, 0.7)   # the gourd's membrane
    return mix((body, 1.0), (buzz, 0.25))


# ---------------------------------------------------------------- fixed, set 4

def svf_bp_env(x, cutoff_fn, q=2.0):
    lo = bp = 0.0
    damp = 1 / q
    out = []
    for i, s in enumerate(x):
        f = 2 * math.sin(math.pi * min(cutoff_fn(i / SR), SR / 6) / SR)
        lo += f * bp
        hi = s - lo - damp * bp
        bp += f * hi
        out.append(bp)
    return out


def impulses(length, times, amps):
    x = [0.0] * length
    for t, a in zip(times, amps):
        i = n(t)
        if i < length:
            x[i] += a
    return x


def cajon():
    bass = sweep(n(0.5), 75, 45, 0.02, 0.14)
    wires = decay(biquad(noise(n(0.5), 230), "bp", 2600, 1.2), 0.07)
    return mix((bass, 1.0), (wires, 0.5))


def djembe():
    slap = modal(n(0.4), [(420, 1.0, 0.08), (700, 0.6, 0.05), (1100, 0.4, 0.03)], strike=0.0002)
    crack = decay(biquad(noise(n(0.03), 231), "hp", 2000, 0.7), 0.008)
    low = sweep(n(0.4), 90, 40, 0.02, 0.1)
    return mix((slap, 1.0), (crack, 0.6), (low, 0.5))


def udu():
    bloop = sweep(n(0.6), 170, -50, 0.06, 0.22)   # the pitch rises as the air settles
    return mix((onepole_lp(bloop, 1200), 1.0), (decay(onepole_lp(noise(n(0.02), 232), 600), 0.006), 0.6))


def agogo():
    return modal(n(1.0), [(900 * r, a, d) for r, a, d in ((1.0, 1.0, 0.35), (2.7, 0.5, 0.2), (5.1, 0.25, 0.1))], strike=0.0001)


def castanets():
    x = impulses(n(0.15), (0.0, 0.016), (1.0, 0.8))
    return mix((biquad(x, "bp", 2800, 10), 1.0), (biquad(x, "bp", 4500, 12), 0.6))


def cuica():
    length = n(0.35)
    tone = glide_osc(length, lambda t: 450 + 500 * math.sin(math.pi * min(1.0, t / 0.3)))
    rough = [s * (1 + 0.3 * r) for s, r in zip(tone, onepole_lp(noise(length, 233), 400))]
    return [s * math.sin(math.pi * i / length) ** 0.7 for i, s in enumerate(rough)]


def vibraslap():
    r = random.Random(234)
    times, amps, t = [], [], 0.0
    while t < 0.9:
        times.append(t)
        amps.append(math.exp(-t / 0.3) * r.uniform(0.6, 1.0))
        t += 0.022 + 0.035 * t
    x = impulses(n(1.0), times, amps)
    return mix((biquad(x, "bp", 2500, 8), 1.0), (biquad(x, "bp", 4100, 10), 0.7), (biquad(x, "bp", 1300, 6), 0.4))


def sleigh_bells():
    r = random.Random(235)
    length = n(0.6)
    times = sorted(r.uniform(0, 0.4) ** 1.5 for _ in range(60))
    x = impulses(length, times, [r.uniform(0.3, 1.0) for _ in times])
    bells = mix((biquad(x, "bp", 6000, 15), 1.0), (biquad(x, "bp", 7100, 12), 0.8), (biquad(x, "bp", 8200, 15), 0.7))
    return mix((bells, 1.0), (decay(metallic_noise(length, 236), 0.12), 0.4))


def mark_tree():
    length = n(1.8)
    out = [0.0] * length
    for k in range(12):
        f = 6000 * 2 ** (-k / 12)
        start = n(0.04 * k)
        tone = modal(length - start, [(f, 1.0, 0.5), (f * 2.4, 0.2, 0.2)], strike=0.0001)
        for i, s in enumerate(tone):
            out[start + i] += s * (0.6 + 0.4 * k / 11)
    return out


def splash():
    x = mix((metallic_noise(n(1.2), 237), 1.0), (biquad(noise(n(1.2), 238), "hp", 6000, 0.7), 0.8))
    return decay(x, 0.3)


def china():
    x = mix((metallic_noise(n(2.0), 239), 1.0), (biquad(noise(n(2.0), 240), "bp", 3500, 0.7), 0.8))
    return decay([math.tanh(3 * s) for s in x], 0.6)


def brush_snare():
    length = n(0.5)
    swish = biquad(noise(length, 241), "bp", 4000, 0.8)
    swish = [s * (math.sin(math.pi * i / n(0.09)) if i < n(0.09) else 0.0) for i, s in enumerate(swish)]
    hit_at = n(0.07)
    body = modal(length - hit_at, [(190, 1.0, 0.05), (340, 0.4, 0.04)], strike=0.001)
    wires = decay(biquad(noise(length - hit_at, 242), "hp", 2500, 0.7), 0.12)
    hit = [0.0] * hit_at + mix((body, 0.4), (wires, 0.7))
    return mix((swish, 0.5), (hit, 1.0))


def stomp():
    thud = sweep(n(0.6), 45, 40, 0.03, 0.12)
    board = modal(n(0.6), [(180, 1.0, 0.06), (410, 0.5, 0.03)], strike=0.001)
    dry = mix((thud, 1.0), (board, 0.5), (decay(onepole_lp(noise(n(0.05), 243), 300), 0.01), 0.6))
    room = [0.0] * len(dry)   # a few early reflections
    for d, g in ((0.023, 0.35), (0.041, 0.25), (0.067, 0.18)):
        o = n(d)
        for i in range(len(dry) - o):
            room[i + o] += g * dry[i]
    return mix((dry, 1.0), (onepole_lp(room, 2000), 1.0))


def thunder():
    length = n(3.5)
    rumble = onepole_lp(onepole_lp(noise(length, 244), 250), 400)
    r = random.Random(245)
    bumps = [(r.uniform(0.1, 2.5), r.uniform(0.3, 1.0), r.uniform(0.1, 0.4)) for _ in range(8)]
    env = []
    for i in range(length):
        t = i / SR
        e = 1.5 * math.exp(-t / 0.08)   # the crack
        for c, a, w in bumps:
            e += a * math.exp(-((t - c) / w) ** 2)
        env.append(e * math.exp(-t / 1.5))
    crack = decay(biquad(noise(length, 246), "hp", 1500, 0.7), 0.05)
    return mix(([s * e for s, e in zip(rumble, env)], 3.0), (crack, 0.4))


def whoosh():
    length = n(1.2)
    x = svf_bp_env(noise(length, 247), lambda t: 300 * 2 ** (3.7 * math.sin(math.pi * t / 1.2)), q=2.0)
    return [s * math.sin(math.pi * i / length) ** 2 for i, s in enumerate(x)]


def sonar():
    ping = [math.sin(TAU * 1500 * i / SR) * math.exp(-i / n(0.12)) for i in range(n(0.5))]
    out = [0.0] * n(1.4)
    for d, g, lp in ((0.0, 1.0, 20000), (0.35, 0.4, 4000), (0.7, 0.18, 2500)):
        o = n(d)
        echo = onepole_lp(ping, lp) if lp < 20000 else ping
        for i, s in enumerate(echo):
            if o + i < len(out):
                out[o + i] += g * s
    return out


def coin_blip():
    length = n(0.4)
    out = []
    for i in range(length):
        t = i / SR
        f = 988 if t < 0.07 else 1319
        sq = 1.0 if (f * t) % 1.0 < 0.5 else -1.0
        out.append(sq * (1.0 if t < 0.07 else math.exp(-(t - 0.07) / 0.1)))
    return onepole_lp(out, 8000)


def ratchet():
    r = random.Random(248)
    times = [k / 38 + r.uniform(-0.002, 0.002) for k in range(19)]
    x = impulses(n(0.55), [max(0.0, t) for t in times], [r.uniform(0.6, 1.0) for _ in times])
    return mix((biquad(x, "bp", 1500, 6), 1.0), (biquad(x, "bp", 3300, 8), 0.6))


def kick909():
    body = sweep(n(0.5), 55, 200, 0.03, 0.25, shape=lambda p: math.tanh(1.5 * math.sin(p)))
    click_ = decay(biquad(noise(n(0.01), 249), "hp", 2000, 0.7), 0.004)
    return mix((body, 1.0), (click_, 0.5))


def siren():
    length = n(1.4)
    x = glide_osc(length, lambda t: 500 + 700 * (0.5 - 0.5 * math.cos(TAU * 1.4 * t)),
                  shape=lambda p: 1.0 if math.sin(p) >= 0 else -1.0)
    e = sustain_env(length, 0.02, 0.2)
    return [s * v for s, v in zip(onepole_lp(x, 3000), e)]


PITCHED = [piano, pluck_bright, pluck_soft, fm_bell, fm_epiano, marimba, glass, organ_perc, brass_stab, formant_ah,
           harp, koto, buzz_string, steel_pan, kalimba, vibes, celesta, tubular, xylo, music_box, clavi, harpsi,
           pluck_bass, acid_blip, sub_drop, square_stab, sync_stab, choir_oo, formant_ee, organ_full, fm_tine,
           fm_glock, fm_bass, pizz, chime_cluster, pad_swell, bowl,
           banjo, sitar, dulcimer, gamelan, bottle, pipe_flute, choir_aa, reed_horn, fm_metal, wobble_pluck,
           mbira, zither, hang_drum, ocarina, accordion, harmonica, clarinet, muted_guitar, ep_bark, reed_piano,
           crystal_pluck, fm_brass, saw_stab, pwm_swell, chip_pluck, toy_piano, crotale, vocal_hum, harmonium, balafon]
FIXED = [click, wood_tick, kick, tom, snare, hat_closed, hat_open, metal_hit, noise_breath, zap,
         kick_tight, kick_boom, kick_drive, snare_tight, snare_fat, rim, clap, snap, tom_low, tom_high, conga,
         bongo, cowbell, clave, shaker, tambourine, crash, ride, hat_pedal, bit_glitch, laser, riser_blip, impact,
         reverse_swell, water_drop, tick_hi, gong,
         woodblock, triangle_hit, cabasa, guiro, timbale, tabla, taiko, spring_boing, static_burst, pitch_drop,
         cajon, djembe, udu, agogo, castanets, cuica, vibraslap, sleigh_bells, mark_tree, splash, china, brush_snare,
         stomp, thunder, whoosh, sonar, coin_blip, ratchet, kick909, siren]


def name_of(fn):
    return "".join(p.capitalize() for p in fn.__name__.split("_"))


def main():
    root = Path(sys.argv[1]) if len(sys.argv) > 1 else Path(__file__).resolve().parent.parent / "presets/OneShots"
    for sub, fns, keytrack in (("Pitched", PITCHED, True), ("Fixed", FIXED, False)):
        d = root / sub
        d.mkdir(parents=True, exist_ok=True)
        for fn in fns:
            name = name_of(fn)
            x = finish(fn())
            write_wav(d / f"{name}.wav", x)
            track = "" if keytrack else " pitch_keytrack=0"
            (d / f"{name}.sfz").write_text(
                f"// Generated by tools/gen_oneshots.py ({'key-tracked, root C4' if keytrack else 'fixed pitch'})\n"
                f"<region> sample={name}.wav pitch_keycenter={ROOT} lokey=0 hikey=127 loop_mode=one_shot{track}\n")
            print(f"{sub}/{name}.wav  {len(x) / SR:.2f}s")


if __name__ == "__main__":
    main()
