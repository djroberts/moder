#!/usr/bin/env python3
"""Generate realistic vocal multisamples in presets/Multisamples/Voice (stdlib only, deterministic).

Twenty sung voices, solo and choral:

  classical   SopranoAah, SopranoOoh, MezzoAah, TenorAah, BaritoneOh, BassOoh, BoySoprano
  pop         FemalePopOoh, FemaleBreathyAah, FemaleDoo, MaleChestAh, MaleFalsetto
  humming     MaleHum, FemaleHum
  choirs      ChoirAah, ChoirOoh, ChoirMmm, WomenChoirAah, MenChoirOoh, ChoirMorph

The model is the source-filter theory of the voice, per singer:
  - glottal source: a mode-locked harmonic series (every partial an exact multiple of the sung pitch)
    with the spectrum of the glottal flow derivative: flat up to the glottal formant (a breathy, open
    glottis puts it low and lifts the fundamental), -6 dB/oct above it, and a second corner (the return
    phase) that opens with vocal effort, so the voice brightens as it swells (lagging the breath);
  - vocal tract: a Klatt-style cascade of seven formant resonators (F1-F5 per vowel, fixed F6 / F7;
    plus the antiformant of a hummed /m/) evaluated as a complex response at each harmonic's moving frequency, so the formants also set
    the phases (a pulse train ringing through the tract, not a smooth additive pad) and vibrato sweeps
    harmonics through the resonances. Formant tables per voice type and vowel (the clustered F3-F5 of
    classical tenors and basses is the singer's formant); sopranos and altos tune F1 to the pitch on
    high notes, as trained singers do; a slow articulatory wander moves every formant;
  - aspiration: periodic noise opened and closed with the glottis (pitch-synchronous), shaped by the
    same tract, plus a little high "air"; an "h" lead-in for the breathy voices, a /d/ burst and
    formant transition for "doo".
Expression: an onset scoop from below, a delayed, wandering vibrato (classical voices wide and early,
pop voices narrow and late, boy sopranos straight), shimmer, jitter, breath wobble and intonation
drift. Choirs: several singers per section, each with their own vocal tract (formant scale and vowel
colour), tuning, vibrato and entry; sections enter by register (SATB). Finally a hall.

Sustains: a 1.5 s baked attack, then a ~4.5 s loop (8 s for the vowel morph). Every rate in the loop
(vibrato, jitter, drift, wobble, formant wander, the morph, detune) is a whole number of cycles per
loop, the noise repeats with the loop and each pitch makes whole periods, so the loop is seamless; a
0.3 s crossfade covers the reverb's settling. 48 kHz 24-bit mono FLAC, zones every 3 semitones over each
voice's range (the outer zones stretch to keys 0 / 127).

Usage: python3 tools/gen_voices.py [--out DIR] [Name ...]   (default: all)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, midi_hz, seed_for, write_flac  # noqa: E402
from gen_strings import add_comps, bake_loop, hall, level, lp1, lp2, pcomps, smooth  # noqa: E402

CTRL = 64             # control-rate block (samples)
ATK = 1.5             # seconds before the loop
LOOP_TARGET = 4.5     # loop length aimed for (whole periods of the pitch)
MAXP = 96             # partials per voice at most
TOP_HZ = 9000.0       # highest partial

# ================================================================== vocal tracts
# Formant (Hz, bandwidth Hz) F1..F5 per voice type and vowel. Classical tables after the sung-vowel
# measurements behind the Csound formant table (tenor / bass F3-F5 clustered: the singer's formant);
# speech-like tables after Peterson & Barney (F1-F3) with typical F4 / F5 for pop voices.

TABLES = {
    "soprano": {
        "a": ((800, 80), (1150, 90), (2900, 120), (3900, 130), (4950, 140)),
        "e": ((350, 60), (2000, 100), (2800, 120), (3600, 150), (4950, 200)),
        "i": ((270, 60), (2140, 90), (2950, 100), (3900, 120), (4950, 120)),
        "o": ((450, 70), (800, 80), (2830, 100), (3800, 130), (4950, 135)),
        "u": ((325, 50), (700, 60), (2700, 170), (3800, 180), (4950, 200)),
    },
    "alto": {
        "a": ((800, 80), (1150, 90), (2800, 120), (3500, 130), (4950, 140)),
        "e": ((400, 60), (1600, 80), (2700, 120), (3300, 150), (4950, 200)),
        "i": ((350, 50), (1700, 100), (2700, 120), (3700, 150), (4950, 200)),
        "o": ((450, 70), (800, 80), (2830, 100), (3500, 130), (4950, 135)),
        "u": ((325, 50), (700, 60), (2530, 170), (3500, 180), (4950, 200)),
    },
    "tenor": {
        "a": ((650, 80), (1080, 90), (2650, 120), (2900, 130), (3250, 140)),
        "e": ((400, 70), (1700, 80), (2600, 100), (3200, 120), (3580, 120)),
        "i": ((290, 40), (1870, 90), (2800, 100), (3250, 120), (3540, 120)),
        "o": ((400, 40), (800, 80), (2600, 100), (2800, 120), (3000, 120)),
        "u": ((350, 40), (600, 60), (2700, 100), (2900, 120), (3300, 120)),
    },
    "bass": {
        "a": ((600, 60), (1040, 70), (2250, 110), (2450, 120), (2750, 130)),
        "e": ((400, 40), (1620, 80), (2400, 100), (2800, 120), (3100, 120)),
        "i": ((250, 60), (1750, 90), (2600, 100), (3050, 120), (3340, 120)),
        "o": ((400, 40), (750, 80), (2400, 100), (2600, 120), (2900, 120)),
        "u": ((350, 40), (600, 80), (2400, 100), (2675, 120), (2950, 120)),
    },
    "male": {
        "a": ((730, 90), (1090, 110), (2440, 170), (3400, 250), (4300, 300)),
        "e": ((530, 70), (1840, 100), (2480, 170), (3400, 250), (4300, 300)),
        "i": ((270, 60), (2290, 100), (3010, 170), (3500, 250), (4300, 300)),
        "o": ((570, 80), (840, 100), (2410, 170), (3400, 250), (4300, 300)),
        "u": ((300, 60), (870, 100), (2240, 170), (3400, 250), (4300, 300)),
    },
    "female": {
        "a": ((850, 100), (1220, 120), (2810, 200), (4000, 300), (4950, 350)),
        "e": ((610, 80), (2330, 120), (2990, 200), (4000, 300), (4950, 350)),
        "i": ((310, 70), (2790, 120), (3310, 200), (4200, 300), (4950, 350)),
        "o": ((590, 90), (920, 110), (2710, 200), (4000, 300), (4950, 350)),
        "u": ((370, 70), (950, 110), (2670, 200), (4000, 300), (4950, 350)),
    },
}
# hummed /m/ (lips closed: low nasal murmur, an antiformant from the closed mouth) and the /d/ locus,
# for low (male) tracts; high tracts scale them by HIGH_SCALE.
HUM = ((260, 90), (1050, 220), (2150, 260), (2850, 320), (3700, 400))
HUM_ZERO = ((820, 130),)
LOCUS_D = ((260, 80), (1700, 120), (2600, 170), (3400, 250), (4300, 300))
HIGH_SCALE = {"soprano": 1.17, "alto": 1.1, "female": 1.17, "tenor": 1.0, "bass": 0.95, "male": 1.0}
# the tract's higher resonances (F6, F7): without them the cascade falls far too steeply above F5
EXTRA = {"soprano": ((5900, 350), (7000, 500)), "alto": ((5800, 350), (6900, 500)),
         "tenor": ((4300, 300), (5400, 450)), "bass": ((4000, 300), (5100, 450)),
         "male": ((5200, 350), (6300, 500)), "female": ((5900, 350), (7000, 500))}


def vowel_formants(table, v):
    if v == "m":
        s = HIGH_SCALE[table]
        return tuple((F * s, B) for F, B in HUM)
    if v == "d":
        s = HIGH_SCALE[table]
        return tuple((F * s, B) for F, B in LOCUS_D)
    return TABLES[table][v]


# ================================================================== voices
# table / vowel: tract; morph: vowels cycled once per loop; frm / frm_tau: onset vowel gliding into the
# vowel; fscale: tract length (formant scale); bw: bandwidth scale; tune: F1 >= tune * pitch (0 = off);
# fvar: per-singer tract variation (choirs).
# fg: glottal formant (multiple of the pitch); h1: extra fundamental; fa_lo / fa_hi: return-phase corner
# (Hz) from no breath to full voice; dyn: brightness = breath^dyn; btau: brightness lag (s).
# breath: aspiration (fraction of the tone's RMS); nlo: its high-pass; nsync: glottal modulation depth;
# air: unshaped high air; burst / burst_tau: /d/ release; hlead / hamp: "h" before voicing (s, level).
# ta: attack (s); over / over_tau: accent overshoot; scoop / scoop_tau: onset pitch (cents from below).
# vib: (rate range Hz, depth range cents); avib: amplitude vibrato; vdelay / vrise: vibrato fade-in;
# jitter: pitch flutter (fraction); drift: intonation drift (cents); wobble: breath wobble;
# shimmer: fast amplitude flutter; fwander: articulatory formant wander (fraction); roll: final low-pass.

BASE = dict(table="male", vowel="a", morph=None, frm=None, frm_tau=0.05, fscale=1.0, bw=1.0, tune=0.0, fvar=0.0,
            fg=1.6, h1=1.0, fa_lo=900.0, fa_hi=3500.0, dyn=1.0, btau=0.06,
            breath=0.08, nlo=500.0, nsync=0.6, air=0.02, burst=0.0, burst_tau=0.008, hlead=0.0, hamp=0.0,
            ta=0.08, over=0.0, over_tau=0.15, scoop=-20.0, scoop_tau=0.08,
            vib=((5.2, 6.0), (20.0, 40.0)), avib=0.05, vdelay=0.25, vrise=0.5,
            jitter=0.003, drift=4.0, wobble=0.03, shimmer=0.02, fwander=0.012, roll=11000.0)

CLASSIC = dict(fg=2.2, fa_lo=1800.0, fa_hi=5200.0, dyn=1.2, breath=0.04, air=0.01, ta=0.09, over=0.05,
               scoop=-15.0, scoop_tau=0.06, vib=((5.4, 6.2), (45.0, 70.0)), avib=0.08, vdelay=0.12, vrise=0.35,
               jitter=0.002, drift=3.0, wobble=0.025, fwander=0.008)
POP = dict(fg=1.8, fa_lo=1300.0, fa_hi=4600.0, breath=0.12, air=0.04, ta=0.07, scoop=-50.0, scoop_tau=0.09,
           vib=((5.0, 5.8), (10.0, 25.0)), avib=0.06, vdelay=0.45, vrise=0.6, bw=1.25)
BREATHY = dict(POP, fg=1.1, h1=1.6, fa_lo=600.0, fa_hi=2000.0, breath=0.4, air=0.12, nsync=0.7, hlead=0.06,
               hamp=0.8, bw=1.6, vib=((4.8, 5.6), (8.0, 18.0)), shimmer=0.03)
HUMMED = dict(vowel="m", fg=1.4, h1=1.3, fa_lo=600.0, fa_hi=1800.0, breath=0.03, air=0.0, ta=0.1, scoop=-20.0,
              vib=((5.0, 5.8), (8.0, 20.0)), vdelay=0.4, bw=1.2, fwander=0.006)
CHOIR = dict(fg=1.9, fa_lo=1300.0, fa_hi=4000.0, breath=0.07, air=0.02, ta=0.14, scoop=-15.0,
             vib=((4.8, 6.0), (12.0, 32.0)), avib=0.06, vdelay=0.3, vrise=0.6, fvar=0.04, bw=1.15)

VOICES = {
    "soprano": dict(CLASSIC, table="soprano", tune=1.08),
    "mezzo": dict(CLASSIC, table="alto", tune=1.05, vib=((5.2, 5.9), (40.0, 65.0))),
    "tenor": dict(CLASSIC, table="tenor", vib=((5.4, 6.2), (40.0, 60.0))),
    "baritone": dict(CLASSIC, table="bass", vowel="o", fscale=1.04, vib=((5.1, 5.8), (40.0, 60.0))),
    "bass": dict(CLASSIC, table="bass", vowel="u", fa_hi=4200.0, vib=((4.9, 5.6), (35.0, 55.0))),
    "boy": dict(table="soprano", vowel="u", fscale=1.08, tune=1.05, fg=1.8, fa_lo=1500.0, fa_hi=3600.0,
                breath=0.06, air=0.02, ta=0.1, scoop=-10.0, vib=((5.0, 5.0), (0.0, 0.0)), avib=0.0,
                jitter=0.0015, drift=2.5, wobble=0.02),
    "fpop": dict(POP, table="female", vowel="u", tune=1.0),
    "fbreathy": dict(BREATHY, table="female", vowel="a", tune=1.0),
    "fdoo": dict(POP, table="female", vowel="u", tune=1.0, frm="d", frm_tau=0.04, burst=0.6, ta=0.025,
                 scoop=-20.0, scoop_tau=0.05, over=0.12, over_tau=0.12),
    "mpop": dict(POP, table="male", vowel="a", fg=2.2, fa_lo=1800.0, fa_hi=5600.0, dyn=1.4, breath=0.07, over=0.1,
                 scoop=-40.0, vib=((5.2, 5.9), (12.0, 28.0))),
    "falsetto": dict(BREATHY, table="male", vowel="u", fscale=1.05, fg=1.05, h1=2.0, breath=0.3,
                     vib=((5.0, 5.7), (10.0, 22.0))),
    "mhum": dict(HUMMED, table="male"),
    "fhum": dict(HUMMED, table="female", tune=1.0),
    "choir_s": dict(CHOIR, table="soprano", tune=1.05),
    "choir_a": dict(CHOIR, table="alto", tune=1.03),
    "choir_t": dict(CHOIR, table="tenor"),
    "choir_b": dict(CHOIR, table="bass"),
}


def voice(name, over=None):
    v = dict(BASE)
    v.update(VOICES[name])
    if over:
        v.update(over)
    return v


# ================================================================== singers

def formant_track(rng, V, f, Ls, tb, onset):
    """Per-block tract: [(F, B/2, F^2 + (B/2)^2)] for the poles and for the zeros."""
    table = V["table"]
    fvar = V["fvar"]
    scale = V["fscale"] * (1 + rng.gauss(0, fvar))
    each = [scale * (1 + rng.gauss(0, fvar * 0.6)) for _ in range(5)]
    bws = [V["bw"] * rng.uniform(0.9, 1.1) for _ in range(5)]
    nb = len(tb)
    wander = []
    for _ in range(5):
        w = [0.0] * nb
        add_comps(w, tb, pcomps(rng, Ls, 1, max(2, int(2.5 * Ls)), 4, 0.5), V["fwander"])
        wander.append(w)

    morph = V["morph"]
    if morph:
        seq = [vowel_formants(table, v) for v in morph]
    target = vowel_formants(table, V["vowel"])
    src = vowel_formants(table, V["frm"]) if V["frm"] else None
    zeros = tuple((F * scale, B / 2) for F, B in HUM_ZERO) if V["vowel"] == "m" else ()
    if zeros and table in ("soprano", "alto", "female"):
        zeros = tuple((F * HIGH_SCALE[table], h) for F, h in zeros)
    zeros = tuple((F, h, F * F + h * h) for F, h in zeros)
    tune = V["tune"] * f
    tau = V["frm_tau"]
    extra = [(F * scale, B / 2, (F * scale) ** 2 + B * B / 4) for F, B in EXTRA[table]]

    out = []
    for b, t in enumerate(tb):
        if morph:
            p = (t / Ls * len(morph)) % len(morph)
            i = int(p)
            u = smooth(p - i)
            A, Bv = seq[i], seq[(i + 1) % len(seq)]
            fr = [(a[0] * (1 - u) + c[0] * u, a[1] * (1 - u) + c[1] * u) for a, c in zip(A, Bv)]
        else:
            fr = list(target)
        if src:
            w = 1.0 if t < onset else math.exp(-(t - onset) / tau)
            fr = [(F * (1 - w) + S[0] * w, B) for (F, B), S in zip(fr, src)]
        poles = []
        for k, (F, B) in enumerate(fr):
            F *= each[k] * (1 + wander[k][b])
            if k == 0 and tune and F < 2 * tune:
                F = (F ** 6 + tune ** 6) ** (1 / 6)       # soft max: F1 follows the pitch on high notes
            h = B * bws[k] / 2
            poles.append((F, h, F * F + h * h))
        out.append((poles + extra, zeros))
    return out


def player_controls(rng, f, V, Ls, tb, onset):
    """Per-block frequency deviation (Hz), voicing amplitude, brightness and aspiration level."""
    nb = len(tb)
    sin, exp = math.sin, math.exp
    hz_ct = f / 1731.0
    dev = [0.0] * nb
    add_comps(dev, tb, pcomps(rng, Ls, int(5 * Ls), int(30 * Ls), 24, 0.6), V["jitter"] * f)
    add_comps(dev, tb, pcomps(rng, Ls, 1, int(1.2 * Ls), 5, 1.0), V["drift"] * hz_ct * rng.uniform(0.7, 1.3))

    von = onset + V["hlead"] + (0.012 if V["burst"] else 0.0)     # voicing starts after "h" / the burst
    (r_lo, r_hi), (d_lo, d_hi) = V["vib"]
    depth = rng.uniform(d_lo, d_hi) * hz_ct
    vsig = [0.0] * nb
    if depth or V["avib"]:
        m = max(1, round(rng.uniform(r_lo, r_hi) * Ls))
        k1, k2 = rng.randint(1, 3), rng.randint(1, 3)
        p0, p1, p2 = rng.random() * TAU, rng.random() * TAU, rng.random() * TAU
        vdel = von + V["vdelay"] * rng.uniform(0.7, 1.3)
        vrise = V["vrise"] * rng.uniform(0.8, 1.2)
        wm, w1, w2 = TAU * m / Ls, TAU * k1 / Ls, TAU * k2 / Ls
        for b, t in enumerate(tb):
            fade = smooth((t - vdel) / vrise)
            if fade:
                v = fade * (1 + 0.2 * sin(w1 * t + p1)) * sin(wm * t + 0.4 * sin(w2 * t + p2) + p0)
                vsig[b] = v
                dev[b] += depth * v
    scoop = V["scoop"] * rng.uniform(0.6, 1.3) * hz_ct
    stau = V["scoop_tau"] * rng.uniform(0.8, 1.25)
    for b, t in enumerate(tb):
        if t >= von:
            dev[b] += scoop * exp(-(t - von) / stau)

    wob = [1.0] * nb
    add_comps(wob, tb, pcomps(rng, Ls, 1, int(3 * Ls), 6, 0.7), V["wobble"])
    add_comps(wob, tb, pcomps(rng, Ls, int(6 * Ls), int(25 * Ls), 16, 0.3), V["shimmer"])

    ta = V["ta"] * rng.uniform(0.8, 1.25)
    over, otau = V["over"] * rng.uniform(0.7, 1.3), V["over_tau"]
    avib, dyn = V["avib"], V["dyn"]
    ab = 1 - exp(-CTRL / (V["btau"] * SR))
    amp, bright, nz = [0.0] * nb, [0.0] * nb, [0.0] * nb
    eb = 0.0
    for b, t in enumerate(tb):
        tn = t - onset
        if tn < 0:
            continue
        n = 0.0
        if V["hamp"]:
            n += V["hamp"] * smooth(tn / 0.025) * exp(-max(0.0, tn - V["hlead"]) / 0.05)
        if V["burst"]:
            n += V["burst"] * smooth(tn / 0.002) * exp(-tn / V["burst_tau"])
        tr = t - von
        a = 0.0
        if tr >= 0:
            e = smooth(tr / ta)
            if over:
                e *= 1 + over * exp(-max(0.0, tr - ta * 0.6) / otau)
            a = e * wob[b] * (1 + avib * vsig[b])
        eb += ab * (a - eb)
        amp[b] = a
        bright[b] = min(1.3, max(0.0, eb) ** dyn)
        nz[b] = n + V["breath"] * a
    return dev, amp, bright, nz


def voice_into(acc, cosbuf, f, V, ctl, track, n, rng):
    """Glottal harmonic series at f + dev per block through the tract (complex response), added into acc."""
    dev, amp, bright, _ = ctl
    N = max(1, min(MAXP, int(TOP_HZ / (f * 1.03))))
    fg = V["fg"] * f
    h1 = V["h1"]
    fa_lo, fa_span = V["fa_lo"], V["fa_hi"] - V["fa_lo"]
    ph = rng.random() * TAU
    i = 0
    a_prev = 0.0
    for b in range(len(dev)):
        end = min(i + CTRL, n)
        fb = f + dev[b]
        w = TAU * fb / SR
        a = amp[b]
        if a == 0.0 and a_prev == 0.0:
            ph = (ph + w * (end - i)) % TAU
            i = end
            continue
        fa = fa_lo + fa_span * bright[b]
        poles, zeros = track[b]
        coefs = []
        for k in range(N, 0, -1):
            x = k * fb
            g = -1j / ((1 + 1j * x / fg) * (1 + 1j * x / fa))   # glottal flow derivative: a negative pulse
            for F, h, num in poles:
                g *= num / (complex(h, x - F) * complex(h, x + F))
            for F, h, num in zeros:
                g *= complex(h, x - F) * complex(h, x + F) / num
            if k == 1:
                g *= h1
            coefs.append(g)
        z = complex(math.cos(ph), math.sin(ph))
        step = complex(math.cos(w), math.sin(w))
        ga, da = a_prev, (a - a_prev) / (end - i)       # amplitude ramps per sample (no control-rate zipper)
        for j in range(i, end):
            z *= step
            ga += da
            p = 0j
            for c in coefs:
                p = p * z + c
            acc[j] += ga * (p * z).imag
            if cosbuf is not None:
                cosbuf[j] = z.real
        ph = (ph + w * (end - i)) % TAU
        a_prev = a
        i = end


def tract_filter(x, track):
    """Time-varying Klatt cascade (unity DC gain) of the per-block tract over x."""
    T = 1.0 / SR
    out = list(x)
    n = len(x)
    st_p = [[0.0, 0.0] for _ in range(8)]
    st_z = [[0.0, 0.0] for _ in range(4)]
    for b, (poles, zeros) in enumerate(track):
        i0, i1 = b * CTRL, min((b + 1) * CTRL, n)
        if i0 >= n:
            break
        for k, (F, h, _) in enumerate(poles):
            r = math.exp(-TAU * h * T)
            B = 2 * r * math.cos(TAU * F * T)
            C = -r * r
            A = 1 - B - C
            s = st_p[k]
            y1, y2 = s
            for j in range(i0, i1):
                y = A * out[j] + B * y1 + C * y2
                y2 = y1
                y1 = y
                out[j] = y
            s[0], s[1] = y1, y2
        for k, (F, h, _) in enumerate(zeros):
            r = math.exp(-TAU * h * T)
            B = 2 * r * math.cos(TAU * F * T)
            C = -r * r
            A = 1 - B - C
            a0, a1, a2 = 1 / A, -B / A, -C / A
            s = st_z[k]
            x1, x2 = s
            for j in range(i0, i1):
                v = out[j]
                out[j] = a0 * v + a1 * x1 + a2 * x2
                x2 = x1
                x1 = v
            s[0], s[1] = x1, x2
    return out


def render_layer(rng, vname, over, f, singers, spread, scatter, Ls, n, start, tb, L):
    """`singers` singers of one voice at f (whole cycles per loop), with aspiration, unit RMS over the loop."""
    V = voice(vname, over)
    tone = [0.0] * n
    cosb = [0.0] * n
    nz_env = [0.0] * len(tb)
    g = 1 / math.sqrt(singers)
    track0 = None
    for s in range(singers):
        k = round(rng.gauss(0, spread / 2) * f / 1731 * Ls) if spread else 0
        fs = f + k / Ls
        onset = 0.004 + rng.uniform(0, scatter)
        ctl = player_controls(rng, fs, V, Ls, tb, onset)
        track = formant_track(rng, V, fs, Ls, tb, onset)
        if track0 is None:
            track0 = track
        ctl = (ctl[0], [a * g for a in ctl[1]], ctl[2], ctl[3])
        voice_into(tone, cosb if s == 0 else None, fs, V, ctl, track, n, rng)
        for b, v in enumerate(ctl[3]):
            nz_env[b] += v * g

    seg = tone[start:start + L]
    t_rms = math.sqrt(sum(v * v for v in seg) / len(seg)) or 1.0

    # aspiration: periodic over the loop, opened by the glottis, shaped by the tract
    nbuf = [rng.uniform(-1, 1) for _ in range(L)]
    raw = [nbuf[(i - start) % L] for i in range(n)]
    noise = [v - lo for v, lo in zip(raw, lp1(raw, V["nlo"]))]
    ns = V["nsync"]
    env = [nz_env[i // CTRL] for i in range(n)]
    noise = [v * e * (1 + ns * c) for v, e, c in zip(noise, env, cosb)]
    noise = tract_filter(noise, track0)
    e_rms = math.sqrt(sum(e * e for e in env[start:start + L]) / L) or 1.0
    n_rms = math.sqrt(sum(v * v for v in noise[start:start + L]) / L) or 1.0
    gn = e_rms / n_rms * t_rms                       # noise RMS = breath x tone RMS
    if V["air"]:
        shift = L // 3
        hi = [nbuf[(i - start + shift) % L] for i in range(n)]
        hi = [v - lo for v, lo in zip(hi, lp1(hi, 4500.0))]
        ga = V["air"] * t_rms / 0.4
        noise = [v * gn + h * e * ga for v, h, e in zip(noise, hi, env)]
    else:
        noise = [v * gn for v in noise]

    out = [a + v for a, v in zip(tone, noise)]
    out = lp2(out, V["roll"], 0.6)
    seg = out[start:start + L]
    rms = math.sqrt(sum(v * v for v in seg) / len(seg)) or 1.0
    return [v / rms for v in out]


# ================================================================== instruments

def span(lo, hi):
    return list(range(lo, hi + 1, 3))


def solo(v, over=None):
    return lambda root: [(v, over, 1, 1.0, 0.0, 0.0)]


def sections(parts, over=None, singers=4):
    """Choir sections entering by register: parts = [(voice, lowest root, highest root), ...]."""
    def lay(root):
        return [(v, over, singers, 1.0, 11.0, 0.06) for v, lo, hi in parts if lo <= root <= hi]
    return lay


SATB = [("choir_s", 58, 127), ("choir_a", 53, 79), ("choir_t", 46, 70), ("choir_b", 0, 62)]
WOMEN = [("choir_s", 58, 127), ("choir_a", 0, 79)]
MEN = [("choir_t", 46, 127), ("choir_b", 0, 62)]

# name: (zone roots, description, layers(root) -> [(voice, overrides, singers, weight, spread ct, scatter s)],
#        hall mix, loop seconds)
INSTRUMENTS = {
    "SopranoAah": (span(58, 85), "operatic soprano on 'ah', wide early vibrato, F1 tuned to the pitch up high",
                   solo("soprano"), 0.2, LOOP_TARGET),
    "SopranoOoh": (span(58, 85), "operatic soprano on 'oo', round and pure", solo("soprano", dict(vowel="u")), 0.2,
                   LOOP_TARGET),
    "MezzoAah": (span(53, 80), "mezzo-soprano on 'ah', dark and warm", solo("mezzo"), 0.2, LOOP_TARGET),
    "TenorAah": (span(46, 73), "operatic tenor on 'ah', ringing singer's formant", solo("tenor"), 0.18, LOOP_TARGET),
    "BaritoneOh": (span(41, 68), "operatic baritone on 'oh'", solo("baritone"), 0.18, LOOP_TARGET),
    "BassOoh": (span(36, 63), "basso profondo on 'oo', deep and covered", solo("bass"), 0.2, LOOP_TARGET),
    "BoySoprano": (span(58, 85), "cathedral boy treble on 'oo', straight tone, no vibrato", solo("boy"), 0.26,
                   LOOP_TARGET),
    "FemalePopOoh": (span(52, 79), "pop / soul female backing 'ooh', scooped, light late vibrato", solo("fpop"),
                     0.14, LOOP_TARGET),
    "FemaleBreathyAah": (span(52, 79), "intimate breathy female 'hah', airy with an 'h' onset", solo("fbreathy"),
                         0.14, LOOP_TARGET),
    "FemaleDoo": (span(52, 79), "jazz backing 'doo': /d/ burst gliding into 'oo'", solo("fdoo"), 0.14,
                  LOOP_TARGET),
    "MaleChestAh": (span(45, 72), "pop / rock male chest voice 'ah', bright and pushed", solo("mpop"), 0.14,
                    LOOP_TARGET),
    "MaleFalsetto": (span(57, 81), "soft breathy male falsetto 'ooh'", solo("falsetto"), 0.16, LOOP_TARGET),
    "MaleHum": (span(38, 65), "male humming 'mm', nasal and closed", solo("mhum"), 0.16, LOOP_TARGET),
    "FemaleHum": (span(50, 77), "female humming 'mm'", solo("fhum"), 0.16, LOOP_TARGET),
    "ChoirAah": (span(36, 84), "mixed choir 'ah', SATB sections entering by register", sections(SATB), 0.3,
                 LOOP_TARGET),
    "ChoirOoh": (span(36, 84), "mixed choir 'oo'", sections(SATB, dict(vowel="u")), 0.3, LOOP_TARGET),
    "ChoirMmm": (span(36, 81), "mixed choir humming 'mm'", sections(SATB, dict(HUMMED, fvar=0.04)), 0.3,
                 LOOP_TARGET),
    "WomenChoirAah": (span(53, 84), "sopranos and altos on 'ah'", sections(WOMEN), 0.3, LOOP_TARGET),
    "MenChoirOoh": (span(36, 67), "tenors and basses on 'oo', monastic", sections(MEN, dict(vowel="u")), 0.32,
                    LOOP_TARGET),
    "ChoirMorph": (span(36, 84), "mixed choir slowly morphing ah > oh > oo > oh over the loop",
                   sections(SATB, dict(morph=("a", "o", "u", "o"))), 0.3, 8.0),
}


def render_sustain(name, root):
    rng = random.Random(seed_for("voice:" + name, root))
    _, _, layers, wet, loop_s = INSTRUMENTS[name]
    f = midi_hz(root)
    cycles = max(1, round(loop_s * f))
    L = round(cycles * SR / f)
    Ls = L / SR
    f = cycles / Ls                                       # retuned by a hair so the loop closes exactly
    start = int(ATK * SR)
    n = start + L
    tb = [b * CTRL / SR for b in range((n + CTRL - 1) // CTRL)]
    mix = [0.0] * n
    for vname, over, singers, w, spread, scatter in layers(root):
        y = render_layer(rng, vname, over, f, singers, spread, scatter, Ls, n, start, tb, L)
        for i, v in enumerate(y):
            mix[i] += w * v
    choir = len(layers(root)) > 1 or layers(root)[0][2] > 1
    return hall(mix, wet, t60=2.6 if choir else 1.9), start, L


# ================================================================== output

def render_zone(job):
    name, idx, root, out_dir = job
    x, start, loop = render_sustain(name, root)
    x = bake_loop(level(x, start, start + loop), start, loop)
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x), start


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Voice"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(INSTRUMENTS)
    for nme in names:
        if nme not in INSTRUMENTS:
            raise SystemExit(f"unknown voice '{nme}' (have: {', '.join(INSTRUMENTS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(INSTRUMENTS[nme][0], start=1)]
    jobs.sort(key=lambda j: (not j[0].startswith(("Choir", "Women", "Men")), j[2]))   # slowest first
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs, chunksize=1)

    for nme in names:
        roots, desc = INSTRUMENTS[nme][0], INSTRUMENTS[nme][1]
        lines = [f"// {nme}: {desc}. Generated by tools/gen_voices.py.",
                 "// Sung onset baked in, seamless sustain loop. Suggested amp envelope: attack 0, "
                 "sustain full, release ~0.3 s.",
                 "", "<group>"]
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - 1
            hi = 127 if idx == len(roots) else root + 1
            lines.append(f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} offset=0 "
                         f"end={length - 1} loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}")
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
