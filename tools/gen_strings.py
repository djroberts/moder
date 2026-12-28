#!/usr/bin/env python3
"""Generate realistic string multisamples in presets/Multisamples/Strings (stdlib only, deterministic).

Twenty string instruments / articulations, modelled on how a bowed string actually sounds rather than
on synth waveforms:

  solo        SoloViolin, SoloViola, SoloCello, SoloBass
  sections    Violins, Violas, Celli, Basses, FullStrings, ChamberStrings, LowStrings
  techniques  SulTasto, SulPonticello, Tremolo, ConSordino, Harmonics, MarcatoStrings, SenzaVibrato
  one-shots   Pizzicato, Spiccato

The model, per player: Helmholtz motion (a band-limited sawtooth at the bridge) whose period jitters
like a real stick-slip string (band-limited random pitch noise), slow intonation drift, a human vibrato
(own rate and depth, both wandering, fading in after the bow catches), bow pressure / speed wobble, an
onset that is slightly out of tune and scratchy before the motion settles, and players entering at
slightly different times and tunings in a section. Per desk: bow-position comb, bow / rosin noise
tuned to the string, then the instrument body: the family's main air and wood modes (A0, CBR, B1-,
B1+), a broad bridge hill and a dense cluster of random higher modes, so vibrato sweeps the partials
through the resonances (the amplitude / timbre shimmer that makes strings sound real). Finally a hall
(eight-line feedback delay network with pre-delay). The family follows the register (bass, cello,
viola, violin) unless the instrument names one. Pizzicato is a plucked waveguide string through the
same bodies.

Sustains: a 2.5 s baked attack, then a ~6 s loop. Every rate in the loop (vibrato, jitter, drift,
tremolo strokes, detune) is a whole number of cycles per loop, the bow noise repeats with the loop and
each pitch makes whole periods, so the loop is seamless; a 0.3 s crossfade covers the reverb's settling.
48 kHz 24-bit mono FLAC, zones every 4 semitones over each instrument's range (the outer zones stretch
to keys 0 / 127).

Usage: python3 tools/gen_strings.py [--out DIR] [Name ...]   (default: all)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, dc_block, midi_hz, seed_for, write_flac  # noqa: E402

CTRL = 32             # control-rate block (samples)
ATK = 2.5             # seconds before the loop
LOOP_TARGET = 6.0     # loop length aimed for (whole periods of the lowest pitch)
XFADE = 0.3


# ================================================================== families (bodies, vibrato)
# modes: (Hz, Q, gain) of the main body resonances; hill: (Hz, Q, gain) bridge hill; dense: range of the
# random higher modes; roll: upper roll-off; vib: rate range (Hz) and depth range (cents, half swing).

FAMILIES = {
    "violin": dict(modes=[(275, 12, 0.55), (405, 14, 0.35), (460, 18, 0.9), (530, 18, 1.0), (700, 14, 0.45),
                          (1000, 12, 0.35)],
                   hill=(2600, 1.4, 0.9), dense=(1100, 6500), roll=7500, vib=((5.4, 6.4), (14, 24)), beta=1 / 9),
    "viola": dict(modes=[(230, 11, 0.55), (340, 13, 0.35), (385, 16, 0.9), (450, 16, 1.0), (600, 13, 0.45),
                         (850, 11, 0.35)],
                  hill=(2050, 1.3, 0.8), dense=(900, 5400), roll=6500, vib=((5.1, 6.1), (13, 22)), beta=1 / 8),
    "cello": dict(modes=[(100, 10, 0.5), (145, 12, 0.35), (175, 15, 0.9), (205, 15, 1.0), (300, 12, 0.5),
                         (450, 10, 0.4)],
                  hill=(1500, 1.2, 0.6), dense=(500, 4200), roll=5500, vib=((4.8, 5.8), (12, 20)), beta=1 / 8),
    "bass": dict(modes=[(60, 8, 0.5), (90, 10, 0.4), (110, 12, 0.9), (130, 12, 0.9), (190, 10, 0.5),
                        (280, 9, 0.4)],
                 hill=(900, 1.1, 0.5), dense=(300, 3000), roll=4000, vib=((4.4, 5.4), (8, 15)), beta=1 / 7),
}


def family_for(midi):
    if midi < 40:
        return "bass"
    if midi < 53:
        return "cello"
    if midi < 60:
        return "viola"
    return "violin"


# ================================================================== styles (articulations)

BASE = dict(ta=0.22, acc=0.0, acc_tau=0.22, vib=1.0, vdelay=0.15, vrise=0.5, jitter=0.0012, drift=2.0,
            wobble=0.05, noise=0.05, burst=0.15, bright=14.0, tone="normal", tremolo=False, spread=7.0,
            scatter=0.04, onset_ct=8.0)

STYLES = {
    "solo": dict(ta=0.12, vdelay=0.12, vrise=0.35, jitter=0.0016, drift=3.0, wobble=0.07, noise=0.07,
                 burst=0.25, spread=0.0, scatter=0.0, onset_ct=12.0),
    "section": dict(),
    "chamber": dict(ta=0.16, noise=0.06, burst=0.2, spread=4.0, scatter=0.025),
    "marcato": dict(ta=0.014, acc=0.9, acc_tau=0.22, vib=0.9, vdelay=0.25, noise=0.06, burst=0.7, scatter=0.02,
                    onset_ct=14.0),
    "tasto": dict(ta=0.32, vib=0.8, noise=0.035, burst=0.08, tone="tasto", onset_ct=5.0),
    "ponticello": dict(ta=0.12, vib=0.6, noise=0.13, burst=0.3, jitter=0.002, tone="pont"),
    "tremolo": dict(ta=0.03, vib=0.35, noise=0.06, burst=0.25, tremolo=True, scatter=0.02),
    "sordino": dict(ta=0.26, vib=0.85, noise=0.04, tone="sordino"),
    "harmonics": dict(ta=0.2, vib=0.35, jitter=0.0006, drift=1.5, noise=0.06, burst=0.1, tone="harm", onset_ct=3.0),
    "senza": dict(vib=0.0, jitter=0.0013, drift=2.5),
}


def style(name):
    s = dict(BASE)
    s.update(STYLES[name])
    return s


# ================================================================== DSP helpers

def smooth(x):
    if x <= 0.0:
        return 0.0
    if x >= 1.0:
        return 1.0
    return x * x * (3 - 2 * x)


def lp1(x, fc):
    a = 1 - math.exp(-TAU * min(fc, 0.45 * SR) / SR)
    y = 0.0
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        y += a * (v - y)
        out[i] = y
    return out


def lp2(x, fc, q=0.707):
    w = TAU * min(fc, 0.45 * SR) / SR
    al = math.sin(w) / (2 * q)
    a0 = 1 + al
    cw = math.cos(w)
    b0 = (1 - cw) / 2 / a0
    b1 = (1 - cw) / a0
    c1, c2 = 2 * cw / a0, -(1 - al) / a0
    x1 = x2 = y1 = y2 = 0.0
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        y = b0 * (v + x2) + b1 * x1 + c1 * y1 + c2 * y2
        x2, x1, y2, y1 = x1, v, y1, y
        out[i] = y
    return out


def bpf_add(x, out, f, q, g):
    """Add g * (constant-peak bandpass of x) into out."""
    w = TAU * f / SR
    al = math.sin(w) / (2 * q)
    a0 = 1 + al
    b = g * al / a0
    c1, c2 = 2 * math.cos(w) / a0, -(1 - al) / a0
    x1 = x2 = y1 = y2 = 0.0
    for i, v in enumerate(x):
        y = b * (v - x2) + c1 * y1 + c2 * y2
        x2 = x1
        x1 = v
        y2 = y1
        y1 = y
        out[i] += y


def ff_comb(x, delay, g):
    """y = x - g * x(t - delay), fractional delay (the bow-position notches)."""
    d = int(delay)
    fr = delay - d
    out = list(x)
    for i in range(d + 1, len(x)):
        out[i] = x[i] - g * (x[i - d] * (1 - fr) + x[i - d - 1] * fr)
    return out


def fb_comb(x, delay, fb):
    d = int(delay)
    fr = delay - d
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        if i > d:
            v += fb * (out[i - d] * (1 - fr) + out[i - d - 1] * fr)
        out[i] = v
    return out


def body(x, fam, rng, hill_scale=1.0, high_scale=1.0):
    """Instrument body: main modes, bridge hill, dense random modes, some direct sound, roll-off."""
    F = FAMILIES[fam]
    out = [0.15 * v for v in x]
    warp = rng.uniform(0.97, 1.03)
    for f, q, g in F["modes"]:
        bpf_add(x, out, f * warp * rng.uniform(0.985, 1.015), q * rng.uniform(0.85, 1.15), g * rng.uniform(0.8, 1.2))
    hf, hq, hg = F["hill"]
    bpf_add(x, out, hf * warp, hq, hg * hill_scale)
    lo, hi = F["dense"]
    for _ in range(14):
        f = lo * (hi / lo) ** rng.random()
        near_hill = math.exp(-math.log(f / hf) ** 2 / (2 * 0.45 ** 2))
        g = rng.uniform(0.12, 0.45) * (0.35 + 0.65 * near_hill) * (hill_scale if f > 1000 else 1.0) * high_scale
        bpf_add(x, out, f, rng.uniform(18, 40), g)
    return lp2(out, F["roll"] * rng.uniform(0.95, 1.05), 0.6)


def hall(x, mix, t60=1.9, damp=0.35, pre_ms=22.0):
    """Eight-line FDN (Hadamard) with pre-delay and damping: a medium concert hall."""
    lens = [int(ms * SR / 1000) for ms in (29.7, 37.1, 41.9, 53.3, 59.9, 67.1, 73.7, 83.9)]
    g = [10 ** (-3 * L / (t60 * SR)) * 0.35355339 for L in lens]
    B = [[0.0] * L for L in lens]
    I = [0] * 8
    lp = [0.0] * 8
    pre = int(pre_ms * SR / 1000)
    pbuf = [0.0] * pre
    pi = 0
    a = 1 - damp
    out = [0.0] * len(x)
    for i, v in enumerate(x):
        d = pbuf[pi]
        pbuf[pi] = v
        pi += 1
        if pi == pre:
            pi = 0
        o = [B[k][I[k]] for k in range(8)]
        for k in range(8):
            lp[k] += a * (o[k] - lp[k])
        s0, s1, s2, s3, s4, s5, s6, s7 = lp
        a0, a1, a2, a3 = s0 + s1, s0 - s1, s2 + s3, s2 - s3
        a4, a5, a6, a7 = s4 + s5, s4 - s5, s6 + s7, s6 - s7
        b0, b1, b2, b3 = a0 + a2, a1 + a3, a0 - a2, a1 - a3
        b4, b5, b6, b7 = a4 + a6, a5 + a7, a4 - a6, a5 - a7
        m = (b0 + b4, b1 + b5, b2 + b6, b3 + b7, b0 - b4, b1 - b5, b2 - b6, b3 - b7)
        for k in range(8):
            B[k][I[k]] = g[k] * m[k] + (d if k & 1 else -d) * 0.5
            I[k] += 1
            if I[k] == lens[k]:
                I[k] = 0
        out[i] = v * (1 - 0.4 * mix) + (o[0] - o[1] + o[2] - o[3] + o[4] - o[5] + o[6] - o[7]) * 0.3 * mix
    return out


# ================================================================== players

def pcomps(rng, Ls, k_lo, k_hi, count, slope=0.0):
    """Random sinusoids at whole cycles per loop (k / Ls Hz), summing to unit RMS: periodic noise."""
    k_lo = max(1, k_lo)
    k_hi = max(k_lo, k_hi)
    ks = rng.sample(range(k_lo, k_hi + 1), min(count, k_hi - k_lo + 1))
    comps = [(TAU * k / Ls, rng.random() * TAU, k ** -slope) for k in ks]
    norm = math.sqrt(sum(c[2] ** 2 for c in comps) / 2) or 1.0
    return [(w, p, a / norm) for w, p, a in comps]


def add_comps(dst, tb, comps, scale):
    sin = math.sin
    for w, p, a in comps:
        g = a * scale
        for b, t in enumerate(tb):
            dst[b] += g * sin(w * t + p)


def player_controls(rng, f, fam, st, Ls, tb, onset):
    """Per-block frequency deviation (Hz), amplitude and bow-noise level for one player."""
    nb = len(tb)
    sin, exp = math.sin, math.exp
    hz_ct = f / 1731.0
    dev = [0.0] * nb
    add_comps(dev, tb, pcomps(rng, Ls, int(6 * Ls), int(40 * Ls), 24, 0.5), st["jitter"] * f)
    add_comps(dev, tb, pcomps(rng, Ls, 1, int(0.8 * Ls), 5, 1.0), st["drift"] * hz_ct * rng.uniform(0.7, 1.3))

    (r_lo, r_hi), (d_lo, d_hi) = FAMILIES[fam]["vib"]
    depth = rng.uniform(d_lo, d_hi) * st["vib"] * hz_ct
    on_ct = rng.uniform(-1, 1) * st["onset_ct"] * hz_ct
    if st["tone"] == "harm":
        depth *= 0.5
    m = max(1, round(rng.uniform(r_lo, r_hi) * Ls))
    k1, k2 = rng.randint(1, 3), rng.randint(1, 3)
    p0, p1, p2 = rng.random() * TAU, rng.random() * TAU, rng.random() * TAU
    vdel = onset + st["vdelay"] * rng.uniform(0.7, 1.4)
    vrise = st["vrise"] * rng.uniform(0.8, 1.3)
    wm, w1, w2 = TAU * m / Ls, TAU * k1 / Ls, TAU * k2 / Ls
    for b, t in enumerate(tb):
        if depth:
            fade = smooth((t - vdel) / vrise)
            if fade:
                D = depth * (1 + 0.25 * sin(w1 * t + p1))
                dev[b] += fade * D * sin(wm * t + 0.5 * sin(w2 * t + p2) + p0)
        if t >= onset:
            dev[b] += on_ct * exp(-(t - onset) / 0.05)

    wob = [1.0] * nb
    add_comps(wob, tb, pcomps(rng, Ls, 1, int(3 * Ls), 6, 0.7), st["wobble"])
    trem = None
    if st["tremolo"]:
        mt = round(rng.uniform(11.0, 15.0) * Ls)
        jit = [0.0] * nb
        add_comps(jit, tb, pcomps(rng, Ls, int(2 * Ls), int(9 * Ls), 8, 0.5), 0.35)
        pt = rng.random() * math.pi
        trem = [abs(sin(math.pi * mt * t / Ls + pt + jit[b])) ** 0.6 for b, t in enumerate(tb)]

    ta = st["ta"] * rng.uniform(0.8, 1.25)
    acc, acc_tau = st["acc"] * rng.uniform(0.8, 1.2), st["acc_tau"]
    amp = [0.0] * nb
    nz = [0.0] * nb
    for b, t in enumerate(tb):
        tr = t - onset
        if tr < 0:
            continue
        e = smooth(tr / ta) * (1 - 0.15 * exp(-tr / 0.04))      # bow catches, then settles
        if acc:
            e *= 1 + acc * exp(-max(0.0, tr - ta) / acc_tau)
        a = e * wob[b]
        noise = st["noise"] * a + st["burst"] * exp(-tr / 0.06) * smooth(tr / 0.004)
        if trem is not None:
            s = trem[b]
            a *= 0.3 + 0.7 * s
            noise += st["noise"] * 3.0 * (1 - s) ** 2 * e
        amp[b] = a
        nz[b] = noise
    return dev, amp, nz


def saw_into(acc, f, dev, amp, ph):
    """Band-limited sawtooth (polyBLEP) at f + dev per block, scaled by amp per block, added into acc."""
    n = len(acc)
    i = 0
    for b in range(len(dev)):
        end = min(i + CTRL, n)
        dt = (f + dev[b]) / SR
        a = amp[b]
        if a == 0.0:
            ph = (ph + dt * (end - i)) % 1.0
            i = end
            continue
        hi = 1.0 - dt
        for j in range(i, end):
            ph += dt
            if ph >= 1.0:
                ph -= 1.0
            if ph < dt:
                u = ph / dt
                s = 2 * ph - 1 - (u + u - u * u - 1)
            elif ph > hi:
                u = (ph - 1) / dt
                s = 2 * ph - 1 - (u * u + u + u + 1)
            else:
                s = 2 * ph - 1
            acc[j] += a * s
        i = end
    return ph


# ================================================================== desks (a group of players on one body)

def tone_filter(x, f, st):
    t = st["tone"]
    if t == "tasto":
        c = min(max(f * 4, 700.0), 3000.0)
        return lp1(lp1(x, c), c * 1.5)
    if t == "pont":
        low = lp1(x, f * 2.5)
        return [0.25 * v + 1.4 * (v - l) for v, l in zip(x, low)]
    if t == "harm":
        c = f * 1.3
        return lp1(lp1(lp1(x, c), c), c * 2)
    if t == "sordino":
        return lp1(x, min(max(f * 8, 1500.0), 5000.0))
    return lp1(x, min(max(f * st["bright"], 2500.0), 10000.0))


def desk(rng, fam, f, players, st, Ls, n, start, tb, L):
    """Render `players` players of one family at frequency f (whole cycles per loop) through one body."""
    src = [0.0] * n
    nz_env = [0.0] * len(tb)
    for _ in range(players):
        k = round(rng.gauss(0, st["spread"] / 2) * f / 1731 * Ls) if st["spread"] else 0
        fp = f + k / Ls
        onset = 0.004 + rng.uniform(0, st["scatter"])
        dev, amp, nz = player_controls(rng, fp, fam, st, Ls, tb, onset)
        g = 1 / math.sqrt(players)
        saw_into(src, fp, dev, [a * g for a in amp], rng.random())
        for b, v in enumerate(nz):
            nz_env[b] += v * g
    src = tone_filter(src, f, st)
    src = ff_comb(src, SR / f * FAMILIES[fam]["beta"] * rng.uniform(0.9, 1.1), 0.45)

    # bow / rosin noise: periodic over the loop, high-passed, partly tuned to the string
    nbuf = [rng.uniform(-1, 1) for _ in range(L)]
    noise = [nbuf[(i - start) % L] * nz_env[i // CTRL] for i in range(n)]
    noise = [v - l for v, l in zip(noise, lp1(noise, 450.0))]
    tuned = fb_comb(noise, SR / f, 0.7)
    pont = 2.0 if st["tone"] == "pont" else 1.0
    src = [s + 0.5 * (a * 0.4 + b * 0.25) * pont for s, a, b in zip(src, noise, tuned)]

    if st["tone"] == "sordino":
        out = body(src, fam, rng, hill_scale=0.35, high_scale=0.5)
        return lp2(out, 2600.0, 0.6)
    return body(src, fam, rng)


def layers_for(name, root):
    """(family, semitone offset, players, weight) layers sounding for a zone."""
    auto = family_for(root)
    if name in SOLO:
        return [(SOLO[name], 0, 1, 1.0)]
    if name in SECTIONS:
        fam, p = SECTIONS[name]
        return [(fam, 0, p, 1.0)]
    if name == "ChamberStrings":
        return [(auto, 0, 3, 1.0)]
    if name == "LowStrings":
        lay = [("cello" if root >= 36 else "bass", 0, 6, 1.0)]
        if root - 12 >= 28:
            lay.append(("bass", -12, 4, 0.7))
        return lay
    if name == "FullStrings":
        lay = []
        if root >= 55:
            lay.append(("violin", 0, 8, 1.0))
        if 48 <= root <= 86:
            lay.append(("viola", 0, 6, 0.75))
        if root < 56:
            lay.append(("cello" if root >= 36 else "bass", 0, 6, 1.0))
        if 48 <= root <= 84:
            lay.append(("cello", -12, 6, 0.6))
        if 40 <= root <= 70:
            lay.append(("bass", -12 if root >= 48 else 0, 4, 0.45))
        return lay
    return [(auto, 0, 6, 1.0)]


def render_sustain(name, root):
    rng = random.Random(seed_for(name, root))
    st = style(STYLE_OF.get(name, "section"))
    lay = layers_for(name, root)
    s_min = min(s for _, s, _, _ in lay)
    f_low = midi_hz(root + s_min)
    cycles = max(1, round(LOOP_TARGET * f_low))
    L = round(cycles * SR / f_low)
    Ls = L / SR
    f_low = cycles / Ls                                  # retuned by a hair so the loop closes exactly
    start = int(ATK * SR)
    n = start + L
    tb = [b * CTRL / SR for b in range((n + CTRL - 1) // CTRL)]
    mix = [0.0] * n
    for fam, semis, players, w in lay:
        f = f_low * 2 ** ((semis - s_min) / 12)
        groups = [players] if players < 4 else [players - players // 2, players // 2]
        for p in groups:
            y = desk(rng, fam, f, p, st, Ls, n, start, tb, L)
            for i, v in enumerate(y):
                mix[i] += w * v
    wet = 0.14 if name in SOLO else (0.18 if name == "ChamberStrings" else 0.26)
    mix = hall(mix, wet)
    return mix, start, L


# ================================================================== one-shots

def pluck(f, n, rng, t60, pos, soft):
    """Waveguide string plucked at `pos` (fraction from the bridge), finger softness `soft` (0..1)."""
    s = 0.15 + 0.35 * soft                    # one-zero loss filter weight (also its delay)
    D = SR / f
    nd = D - s
    N = int(nd - 0.2)
    d = nd - N
    C = (1 - d) / (1 + d)
    g = 10 ** (-3 / (t60 * f))
    pk = max(1, min(N - 2, int(pos * N)))
    buf = [(i / pk if i < pk else (N - i) / (N - pk)) for i in range(N)]
    m = sum(buf) / N
    buf = [v - m for v in buf]
    for _ in range(1 + int(soft * 3)):          # the finger rounds the shape
        buf = [(buf[i - 1] + 2 * buf[i] + buf[(i + 1) % N]) / 4 for i in range(N)]
    out = [0.0] * n
    p = 0
    prev = ap_x = ap_y = 0.0
    for i in range(n):
        x0 = buf[p]
        lpv = (1 - s) * x0 + s * prev
        prev = x0
        ap = C * lpv + ap_x - C * ap_y
        ap_x, ap_y = lpv, ap
        buf[p] = g * ap
        out[i] = x0
        p += 1
        if p == N:
            p = 0
    # bridge force ~ slope of the string near the bridge: differentiate a little
    return [v - 0.6 * out[i - 1] if i else v for i, v in enumerate(out)]


def render_pizzicato(root):
    rng = random.Random(seed_for("Pizzicato", root))
    fam = family_for(root)
    f0 = midi_hz(root)
    t60 = min(max(2.2 * (110 / f0) ** 0.5, 0.35), 4.0)
    n = int(min(4.5, t60 * 1.2 + 1.0) * SR)
    players = 6
    mix = [0.0] * n
    for grp in (3, 3):
        acc = [0.0] * n
        for _ in range(grp):
            f = f0 * 2 ** (rng.gauss(0, 4) / 1200)
            off = int(rng.uniform(0, 0.03) * SR)
            y = pluck(f, n - off, rng, t60 * rng.uniform(0.85, 1.15), rng.uniform(0.25, 0.4), rng.uniform(0.5, 0.9))
            sn = 0.0
            for i, v in enumerate(y):                  # finger snap: a few ms of noise
                if i < 240:
                    sn = rng.uniform(-1, 1) * (1 - i / 240) * 0.15
                acc[i + off] += v / math.sqrt(players) + (sn if i < 240 else 0.0)
        y = body(acc, fam, rng)
        for i, v in enumerate(y):
            mix[i] += v
    mix = hall(mix, 0.3)
    return mix


def render_spiccato(root):
    """Short bounced bow strokes: a bowed burst that lets the string ring briefly."""
    rng = random.Random(seed_for("Spiccato", root))
    fam = family_for(root)
    st = style("section")
    st.update(vib=0.0, jitter=0.0018, onset_ct=10.0, noise=0.08, burst=0.6, ta=0.006)
    f0 = midi_hz(root)
    n = int(2.2 * SR)
    Ls = n / SR
    tb = [b * CTRL / SR for b in range((n + CTRL - 1) // CTRL)]
    mix = [0.0] * n
    exp = math.exp
    for grp in (3, 3):
        bow = [0.0] * n
        ring = [0.0] * n
        nz_env = [0.0] * len(tb)
        for _ in range(grp):
            fp = f0 * 2 ** (rng.gauss(0, 4) / 1200)
            onset = 0.004 + rng.uniform(0, 0.025)
            dev, amp, nz = player_controls(rng, fp, fam, st, Ls, tb, onset)
            lift = rng.uniform(0.06, 0.09)
            ab, ar = [0.0] * len(tb), [0.0] * len(tb)
            for b, t in enumerate(tb):
                tr = t - onset
                if tr < 0:
                    continue
                ab[b] = amp[b] * exp(-tr / lift) / math.sqrt(grp)
                ar[b] = amp[b] * (1 - exp(-tr / lift)) * exp(-tr / 0.35) * 0.5 / math.sqrt(grp)
                nz_env[b] += nz[b] * exp(-tr / 0.05) / math.sqrt(grp)
            ph = rng.random()
            saw_into(bow, fp, dev, ab, ph)
            saw_into(ring, fp, dev, ar, ph)
        bow = lp1(bow, min(max(f0 * 12, 2500.0), 10000.0))
        ring = lp1(lp1(ring, f0 * 3), f0 * 5)
        src = [a + b for a, b in zip(bow, ring)]
        noise = [rng.uniform(-1, 1) * nz_env[i // CTRL] for i in range(n)]
        noise = [v - l for v, l in zip(noise, lp1(noise, 600.0))]
        src = [s + 0.3 * v for s, v in zip(src, noise)]
        src = ff_comb(src, SR / f0 * FAMILIES[fam]["beta"], 0.45)
        y = body(src, fam, rng)
        for i, v in enumerate(y):
            mix[i] += v
    return hall(mix, 0.3)


# ================================================================== instruments

SOLO = {"SoloViolin": "violin", "SoloViola": "viola", "SoloCello": "cello", "SoloBass": "bass"}
SECTIONS = {"Violins": ("violin", 8), "Violas": ("viola", 6), "Celli": ("cello", 6), "Basses": ("bass", 4)}
STYLE_OF = {"SoloViolin": "solo", "SoloViola": "solo", "SoloCello": "solo", "SoloBass": "solo",
            "ChamberStrings": "chamber", "SulTasto": "tasto", "SulPonticello": "ponticello", "Tremolo": "tremolo",
            "ConSordino": "sordino", "Harmonics": "harmonics", "MarcatoStrings": "marcato",
            "SenzaVibrato": "senza"}


def span(lo, hi):
    return list(range(lo, hi + 1, 4))


FULL = span(28, 100)
INSTRUMENTS = {
    "SoloViolin": (span(55, 99), "solo violin, expressive vibrato, close and woody"),
    "SoloViola": (span(48, 88), "solo viola, darker and nasal, warm vibrato"),
    "SoloCello": (span(36, 80), "solo cello, rich low body, singing vibrato"),
    "SoloBass": (span(28, 64), "solo double bass, bowed, slow vibrato, deep body"),
    "Violins": (span(55, 99), "violin section of eight, two desks, staggered entries"),
    "Violas": (span(48, 88), "viola section of six"),
    "Celli": (span(36, 80), "cello section of six"),
    "Basses": (span(28, 64), "double bass section of four"),
    "FullStrings": (FULL, "full string orchestra: violins, violas, celli and basses voiced in octaves by register"),
    "ChamberStrings": (FULL, "chamber trio per note, intimate, smaller room"),
    "LowStrings": (span(36, 76), "celli with basses an octave below, cinematic low end"),
    "SulTasto": (FULL, "section bowing over the fingerboard: soft, flautando, dark"),
    "SulPonticello": (FULL, "section bowing near the bridge: glassy, airy, edgy overtones"),
    "Tremolo": (FULL, "section bowed tremolo: rapid unsynchronised bow strokes"),
    "ConSordino": (FULL, "muted section: veiled, soft, intimate"),
    "Harmonics": (span(52, 100), "section flageolet harmonics: pure, airy, whistling"),
    "MarcatoStrings": (FULL, "section marcato: accented bite, then sustain"),
    "SenzaVibrato": (FULL, "section without vibrato: straight, still, slightly chorused"),
    "Pizzicato": (FULL, "section pizzicato, plucked waveguide strings through the bodies"),
    "Spiccato": (FULL, "section spiccato: short bounced bow strokes"),
}
ONESHOT = {"Pizzicato": render_pizzicato, "Spiccato": render_spiccato}


# ================================================================== output

def level(x, ref_from, ref_to, target_rms=0.2, max_peak=0.9):
    x = dc_block(x, cutoff=12.0)
    seg = x[ref_from:ref_to]
    rms = math.sqrt(sum(v * v for v in seg) / len(seg)) or 1.0
    peak = max(abs(v) for v in x) or 1.0
    g = min(target_rms / rms, max_peak / peak)
    fi = int(0.001 * SR)
    return [v * g * min(i / fi, 1.0) for i, v in enumerate(x)]


def bake_loop(x, start, loop):
    le, X = start + loop, int(XFADE * SR)
    src = x[:]
    for i in range(le - X, le):
        t = (i - (le - X)) / X
        x[i] = src[i] * (1 - t) + src[i - loop] * t
    return x


def render_zone(job):
    name, idx, root, out_dir = job
    if name in ONESHOT:
        x = ONESHOT[name](root)
        x = level(x, 0, min(len(x), int(0.4 * SR)), target_rms=0.22)
        ls = None
    else:
        x, start, loop = render_sustain(name, root)
        x = bake_loop(level(x, start, start + loop), start, loop)
        ls = start
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), ls


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Strings"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(INSTRUMENTS)
    for nme in names:
        if nme not in INSTRUMENTS:
            raise SystemExit(f"unknown string '{nme}' (have: {', '.join(INSTRUMENTS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(INSTRUMENTS[nme][0], start=1)]
    jobs.sort(key=lambda j: j[0] != "FullStrings")        # the slowest first
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs, chunksize=1)

    for nme in names:
        roots, desc = INSTRUMENTS[nme]
        oneshot = nme in ONESHOT
        lines = [f"// {nme}: {desc}. Generated by tools/gen_strings.py.",
                 "// One-shots that ring out. Suggested amp envelope: attack 0, sustain full, release ~0.4 s."
                 if oneshot else
                 "// Bowed attack baked in, seamless sustain loop. Suggested amp envelope: attack 0, sustain full, "
                 "release ~0.5 s.",
                 "", "<group>"]
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - 2
            hi = 127 if idx == len(roots) else root + 1
            line = (f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} "
                    f"offset=0 end={length - 1} ")
            line += "loop_mode=one_shot" if oneshot else f"loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}"
            lines.append(line)
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
