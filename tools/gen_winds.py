#!/usr/bin/env python3
"""Generate realistic wind multisamples in presets/Multisamples/Wind (stdlib only, deterministic).

Twenty woodwind and brass instruments, modelled on how a blown instrument actually sounds rather than
on synth waveforms:

  flutes      Flute, AltoFlute, Piccolo, Recorder, PanFlute
  reeds       Oboe, EnglishHorn, Clarinet, BassClarinet, Bassoon
  saxophones  AltoSax, TenorSax, BaritoneSax
  brass       FrenchHorn, Trumpet, MutedTrumpet, Trombone, Tuba
  ensembles   BrassSection, WoodwindEnsemble

The model, per player: a mode-locked harmonic tone (additive, every partial an exact multiple of the
played pitch) whose spectrum is shaped by
  - the excitation: spectral slope, odd / even balance (the clarinet's and stopped pan pipe's missing
    even harmonics, returning above the bore cutoff for the clarinet), a weak fundamental for the double
    reeds;
  - dynamic brightness: the roll-off frequency follows the breath (lagging it), so brass opens from a
    dull start into a bright "bwah" and every breath wobble moves the timbre (spectral enrichment);
  - fixed resonances: the instrument's formants (oboe ~1.1 kHz, bassoon ~470 Hz, sax and brass
    formants, the harmon mute's narrow peak) and the bell's radiation high-pass, evaluated at each
    partial's moving frequency so vibrato sweeps partials through the resonances.
Articulation: flute / recorder chiff (noise burst with a leading octave partial), tongued reeds and
brass with a pitch scoop from below and an accent overshoot, players' slightly different onsets and
tunings in the ensembles. Expression: a delayed, wandering vibrato (pitch and amplitude; flutes mostly
amplitude, clarinet and brass nearly none), breath wobble, period jitter and intonation drift. Breath
noise: band-limited, partly tuned to the pipe (comb) and pitch-synchronous (modulated by the tone's
phase, as in a real jet or reed). Finally a hall (the strings' eight-line FDN).

Sustains: a 1.5 s baked attack, then a ~4.5 s loop. Every rate in the loop (vibrato, jitter, drift,
wobble, detune) is a whole number of cycles per loop, the breath noise repeats with the loop and each
pitch makes whole periods, so the loop is seamless; a 0.3 s crossfade covers the reverb's settling.
48 kHz 24-bit mono FLAC, zones every 4 semitones over each instrument's sounding range (the outer zones
stretch to keys 0 / 127).

Usage: python3 tools/gen_winds.py [--out DIR] [Name ...]   (default: all)
"""
import cmath
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, midi_hz, seed_for, write_flac  # noqa: E402
from gen_strings import add_comps, bake_loop, fb_comb, hall, level, lp1, lp2, pcomps, smooth  # noqa: E402

CTRL = 64             # control-rate block (samples)
ATK = 1.5             # seconds before the loop
LOOP_TARGET = 4.5     # loop length aimed for (whole periods of the pitch)
MAXP = 64             # partials per voice at most


# ================================================================== timbres
# slope: partial k ~ k^-slope; fc_lo / fc_hi: e-fold roll-off (Hz above the fundamental) from no breath
# to full breath; dyn: brightness = breath^dyn; btau: brightness lag (s); even / even_hz: even partial
# weight below even_hz (Hz); h1: fundamental weight; h2_atk: leading octave at the onset;
# formants: (Hz, bandwidth, gain) on top of floor; rad: bell radiation high-pass (Hz); roll: final low-pass.
# noise: breath level; nlo / nhi: its band; ncomb: part tuned to the pipe; nsync: pitch-synchronous depth;
# chiff / chiff_tau: onset noise burst; ta: attack (s); blat / blat_tau: accent overshoot;
# scoop / scoop_tau: onset pitch offset (cents, negative = from below);
# vib: (rate range Hz, depth range cents); avib: amplitude vibrato; vdelay / vrise: vibrato fade-in;
# jitter: period jitter (fraction); drift: intonation drift (cents); wobble: breath wobble.

BASE = dict(slope=0.5, fc_lo=600.0, fc_hi=2500.0, dyn=1.0, btau=0.03, even=1.0, even_hz=1e9, h1=1.0, h2_atk=0.0,
            formants=(), floor=1.0, rad=0.0, roll=12000.0,
            noise=0.015, nlo=1200.0, nhi=7000.0, ncomb=0.2, nsync=0.4, chiff=0.05, chiff_tau=0.012,
            ta=0.045, blat=0.0, blat_tau=0.1, scoop=0.0, scoop_tau=0.04,
            vib=((5.0, 5.6), (0.0, 0.0)), avib=0.0, vdelay=0.3, vrise=0.6,
            jitter=0.0006, drift=2.0, wobble=0.03)

FLUTE = dict(slope=0.0, dyn=0.8, btau=0.05, noise=0.05, nlo=1600.0, nhi=9000.0, ncomb=0.5, nsync=0.45,
             chiff=0.22, chiff_tau=0.025, h2_atk=0.9, ta=0.07, avib=0.12, vdelay=0.25, vrise=0.5,
             jitter=0.0008, wobble=0.04, formants=((2400, 2000, 0.25),), floor=1.0, roll=10000.0)
CLAR = dict(slope=0.7, dyn=0.9, even=0.12, ta=0.04, noise=0.012, nlo=1500.0, nhi=6000.0, ncomb=0.15,
            chiff=0.06, scoop=-6.0, jitter=0.0004, drift=1.5, wobble=0.025)
DREED = dict(dyn=1.0, noise=0.012, ta=0.035, chiff=0.07, blat=0.08, scoop=-10.0, scoop_tau=0.03, avib=0.07,
             vdelay=0.28, jitter=0.0006)
SAX = dict(slope=0.5, dyn=1.3, btau=0.035, noise=0.022, nlo=900.0, nhi=7000.0, ncomb=0.2, nsync=0.55,
           chiff=0.06, ta=0.04, blat=0.15, blat_tau=0.12, scoop=-25.0, scoop_tau=0.05, avib=0.06, vdelay=0.35,
           vrise=0.7, jitter=0.0008, drift=3.0, wobble=0.04)
BRASS = dict(slope=0.2, dyn=2.0, btau=0.04, noise=0.005, nlo=800.0, nhi=5000.0, ncomb=0.1, nsync=0.6,
             chiff=0.04, chiff_tau=0.008, ta=0.035, blat=0.22, blat_tau=0.1, scoop=-35.0, scoop_tau=0.03,
             vdelay=0.6, vrise=1.0, jitter=0.0004, drift=1.5, wobble=0.035)

TIMBRES = {
    "flute": dict(FLUTE, fc_lo=400.0, fc_hi=780.0, vib=((4.8, 5.6), (8.0, 16.0))),
    "altoflute": dict(FLUTE, fc_lo=330.0, fc_hi=620.0, noise=0.075, vib=((4.6, 5.3), (6.0, 14.0)), roll=8500.0),
    "piccolo": dict(FLUTE, fc_lo=650.0, fc_hi=1150.0, noise=0.035, vib=((5.2, 6.0), (8.0, 16.0)),
                    jitter=0.0009),
    "recorder": dict(FLUTE, fc_lo=360.0, fc_hi=560.0, even=0.55, dyn=0.4, noise=0.05, ncomb=0.55, chiff=0.38,
                     chiff_tau=0.018, h2_atk=1.3, ta=0.02, vib=((5.0, 5.0), (0.0, 0.0)), avib=0.0, drift=2.5,
                     jitter=0.0009),
    "panflute": dict(FLUTE, fc_lo=380.0, fc_hi=660.0, even=0.04, dyn=0.6, noise=0.13, ncomb=0.5, chiff=0.6,
                     chiff_tau=0.035, h2_atk=0.0, ta=0.05, scoop=-40.0, scoop_tau=0.06,
                     vib=((4.6, 5.4), (4.0, 10.0)), avib=0.14, jitter=0.0012, drift=3.0),
    "clarinet": dict(CLAR, fc_lo=700.0, fc_hi=1900.0, even_hz=1800.0,
                     formants=((1500, 900, 0.4), (3200, 1500, 0.3)), floor=1.0),
    "bassclarinet": dict(CLAR, fc_lo=450.0, fc_hi=1300.0, even=0.1, even_hz=1000.0,
                         formants=((600, 500, 0.6), (1800, 900, 0.25)), floor=0.8, roll=7000.0, noise=0.016),
    "oboe": dict(DREED, slope=0.3, fc_lo=1400.0, fc_hi=3300.0, h1=0.45,
                 formants=((1150, 500, 1.6), (2900, 900, 0.7)), floor=0.35, vib=((5.0, 5.8), (10.0, 18.0))),
    "englishhorn": dict(DREED, slope=0.3, fc_lo=1200.0, fc_hi=2700.0, h1=0.55,
                        formants=((950, 420, 1.6), (2400, 800, 0.6)), floor=0.35, vib=((4.8, 5.5), (8.0, 15.0))),
    "bassoon": dict(DREED, slope=0.4, fc_lo=900.0, fc_hi=2000.0, h1=0.5,
                    formants=((470, 200, 1.8), (1150, 380, 0.9), (2600, 900, 0.3)), floor=0.3,
                    vib=((4.8, 5.4), (5.0, 12.0)), roll=8000.0),
    "altosax": dict(SAX, fc_lo=1300.0, fc_hi=3500.0, formants=((620, 420, 1.3), (1900, 700, 0.8), (3000, 1200, 0.5)),
                    floor=0.45, vib=((5.0, 5.6), (12.0, 22.0))),
    "tenorsax": dict(SAX, fc_lo=1000.0, fc_hi=2900.0, noise=0.03,
                     formants=((460, 320, 1.4), (1500, 600, 0.8), (2600, 1100, 0.5)), floor=0.45,
                     vib=((4.8, 5.4), (12.0, 20.0))),
    "barisax": dict(SAX, fc_lo=800.0, fc_hi=2200.0, noise=0.028,
                    formants=((330, 240, 1.4), (1100, 500, 0.8), (2200, 1000, 0.4)), floor=0.45,
                    vib=((4.6, 5.2), (6.0, 12.0)), roll=9000.0),
    "horn": dict(BRASS, slope=0.3, fc_lo=300.0, fc_hi=1300.0, dyn=1.8, btau=0.06, formants=((420, 300, 1.0),),
                 floor=0.6, rad=120.0, roll=4000.0, ta=0.07, scoop=-30.0, blat=0.1, vib=((4.8, 5.4), (0.0, 3.0)),
                 noise=0.006),
    "trumpet": dict(BRASS, fc_lo=550.0, fc_hi=3800.0, formants=((1300, 700, 1.0), (2600, 1200, 0.5)), floor=0.5,
                    rad=450.0, ta=0.025, blat=0.3, scoop=-40.0, scoop_tau=0.025, vib=((5.2, 6.0), (2.0, 8.0))),
    "mutedtrumpet": dict(BRASS, fc_lo=1500.0, fc_hi=3500.0, dyn=1.2, h1=0.15,
                         formants=((1650, 350, 2.2), (3600, 900, 1.0), (5500, 1500, 0.4)), floor=0.04,
                         rad=900.0, ta=0.03, blat=0.15, noise=0.008, vib=((5.2, 5.9), (4.0, 10.0)), vdelay=0.4),
    "trombone": dict(BRASS, fc_lo=400.0, fc_hi=2400.0, formants=((560, 350, 1.0), (1300, 700, 0.5)), floor=0.5,
                     rad=200.0, ta=0.04, blat=0.2, scoop=-30.0, vib=((5.0, 5.6), (0.0, 4.0))),
    "tuba": dict(BRASS, fc_lo=180.0, fc_hi=900.0, dyn=1.6, formants=((260, 180, 1.0), (700, 400, 0.4)), floor=0.5,
                 rad=50.0, ta=0.06, scoop=-25.0, blat=0.12, roll=3000.0, vib=((4.6, 5.2), (0.0, 3.0))),
}


def timbre(name):
    t = dict(BASE)
    t.update(TIMBRES[name])
    return t


# ================================================================== players

def player_controls(rng, f, T, Ls, tb, onset):
    """Per-block frequency deviation (Hz), amplitude, brightness, octave boost and breath-noise level."""
    nb = len(tb)
    sin, exp = math.sin, math.exp
    hz_ct = f / 1731.0
    dev = [0.0] * nb
    add_comps(dev, tb, pcomps(rng, Ls, int(6 * Ls), int(40 * Ls), 24, 0.5), T["jitter"] * f)
    add_comps(dev, tb, pcomps(rng, Ls, 1, int(0.8 * Ls), 5, 1.0), T["drift"] * hz_ct * rng.uniform(0.7, 1.3))

    (r_lo, r_hi), (d_lo, d_hi) = T["vib"]
    depth = rng.uniform(d_lo, d_hi) * hz_ct
    vsig = [0.0] * nb
    if depth or T["avib"]:
        m = max(1, round(rng.uniform(r_lo, r_hi) * Ls))
        k1, k2 = rng.randint(1, 3), rng.randint(1, 3)
        p0, p1, p2 = rng.random() * TAU, rng.random() * TAU, rng.random() * TAU
        vdel = onset + T["vdelay"] * rng.uniform(0.7, 1.4)
        vrise = T["vrise"] * rng.uniform(0.8, 1.3)
        wm, w1, w2 = TAU * m / Ls, TAU * k1 / Ls, TAU * k2 / Ls
        for b, t in enumerate(tb):
            fade = smooth((t - vdel) / vrise)
            if fade:
                v = fade * (1 + 0.25 * sin(w1 * t + p1)) * sin(wm * t + 0.5 * sin(w2 * t + p2) + p0)
                vsig[b] = v
                dev[b] += depth * v
    scoop = T["scoop"] * rng.uniform(0.6, 1.3) * hz_ct
    stau = T["scoop_tau"] * rng.uniform(0.8, 1.25)
    for b, t in enumerate(tb):
        if t >= onset:
            dev[b] += scoop * exp(-(t - onset) / stau)

    wob = [1.0] * nb
    add_comps(wob, tb, pcomps(rng, Ls, 1, int(3 * Ls), 6, 0.7), T["wobble"])

    ta = T["ta"] * rng.uniform(0.8, 1.25)
    blat, btau = T["blat"] * rng.uniform(0.7, 1.3), T["blat_tau"]
    avib, dyn = T["avib"], T["dyn"]
    ab = 1 - exp(-CTRL / (T["btau"] * SR))
    amp, bright, h2, nz = [0.0] * nb, [0.0] * nb, [1.0] * nb, [0.0] * nb
    eb = 0.0
    for b, t in enumerate(tb):
        tr = t - onset
        if tr < 0:
            continue
        e = smooth(tr / ta)
        if blat:
            e *= 1 + blat * exp(-max(0.0, tr - ta * 0.6) / btau)
        a = e * wob[b] * (1 + avib * vsig[b])
        eb += ab * (a - eb)
        amp[b] = a
        bright[b] = min(1.4, max(0.0, eb) ** dyn)
        h2[b] = 1 + T["h2_atk"] * exp(-tr / 0.04)
        nz[b] = T["noise"] * a + T["chiff"] * exp(-tr / T["chiff_tau"]) * smooth(tr / 0.003)
    return dev, amp, bright, h2, nz


def spectral_env(T):
    forms = [(F, bw / 2, g) for F, bw, g in T["formants"]]
    floor, rad = T["floor"], T["rad"]

    def env(x):
        v = floor
        for F, hw, g in forms:
            d = (x - F) / hw
            v += g / (1 + d * d)
        if rad:
            v *= x / math.sqrt(x * x + rad * rad)
        return v
    return env


def voice_into(acc, cosbuf, rng, f, T, ctl, n):
    """Additive mode-locked tone at f + dev per block, partials shaped per block, added into acc."""
    dev, amp, bright, h2, _ = ctl
    top = min(16000.0, max(5 * T["fc_hi"], 8000.0), 0.42 * SR)
    N = max(1, min(MAXP, int(top / (f * 1.02))))
    env = spectral_env(T)
    rect, exp = cmath.rect, math.exp
    base = []
    for k in range(1, N + 1):
        w = k ** -T["slope"]
        if k == 1:
            w *= T["h1"]
        if k % 2 == 0 and k * f < T["even_hz"]:
            w *= T["even"]
        elif k % 2 == 0 and T["even"] < 1.0:
            w *= max(T["even"], 0.7)
        base.append(w)
    rot = [1 + 0j] + [rect(1, rng.random() * TAU) for _ in range(N - 1)]
    fc_lo, fc_span = T["fc_lo"], T["fc_hi"] - T["fc_lo"]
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
        rk = -fb / (fc_lo + fc_span * bright[b])
        coefs = []
        for k in range(N, 0, -1):
            g = base[k - 1] * exp(rk * (k - 1)) * env(k * fb)
            if k == 2:
                g *= h2[b]
            coefs.append(g * rot[k - 1])
        z = rect(1, ph)
        step = rect(1, w)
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


def render_layer(rng, tname, f, players, spread, scatter, Ls, n, start, tb, L):
    """`players` players of one timbre at f (whole cycles per loop), with breath noise, unit RMS over the loop."""
    T = timbre(tname)
    tone = [0.0] * n
    cosb = [0.0] * n
    nz_env = [0.0] * len(tb)
    g = 1 / math.sqrt(players)
    for p in range(players):
        k = round(rng.gauss(0, spread / 2) * f / 1731 * Ls) if spread else 0
        fp = f + k / Ls
        onset = 0.004 + rng.uniform(0, scatter)
        ctl = player_controls(rng, fp, T, Ls, tb, onset)
        ctl = ([d for d in ctl[0]], [a * g for a in ctl[1]], ctl[2], ctl[3], ctl[4])
        voice_into(tone, cosb if p == 0 else None, rng, fp, T, ctl, n)
        for b, v in enumerate(ctl[4]):
            nz_env[b] += v * g

    # breath: periodic over the loop, band-limited, partly tuned to the pipe, pitch-synchronous
    nbuf = [rng.uniform(-1, 1) for _ in range(L)]
    noise = [nbuf[(i - start) % L] * nz_env[i // CTRL] for i in range(n)]
    noise = [v - l for v, l in zip(noise, lp1(noise, T["nlo"]))]
    noise = lp1(noise, T["nhi"])
    if T["ncomb"]:
        tuned = fb_comb(noise, SR / f, 0.75)
        noise = [v * (1 - T["ncomb"]) + 0.5 * t * T["ncomb"] for v, t in zip(noise, tuned)]
    ns = T["nsync"]
    noise = [v * (1 + ns * c) for v, c in zip(noise, cosb)]

    out = [a + 6.0 * v for a, v in zip(tone, noise)]
    out = lp2(out, T["roll"], 0.6)
    seg = out[start:start + L]
    rms = math.sqrt(sum(v * v for v in seg) / len(seg)) or 1.0
    return [v / rms for v in out]


# ================================================================== instruments

def span(lo, hi):
    return list(range(lo, hi + 1, 4))


def solo(t):
    return lambda root: [(t, 1, 1.0, 0.0, 0.0)]


def brass_section(root):
    lay = []
    if root >= 54:
        lay.append(("trumpet", 3, 1.0, 6.0, 0.03))
    if 36 <= root <= 77:
        lay.append(("horn", 4, 0.9, 6.0, 0.035))
    if 40 <= root <= 74:
        lay.append(("trombone", 3, 0.9, 6.0, 0.03))
    if root < 44:
        lay.append(("tuba", 1, 0.8, 0.0, 0.02))
    return lay


def woodwind_ensemble(root):
    lay = []
    if root >= 60:
        lay.append(("flute", 2, 0.9, 5.0, 0.025))
    if 58 <= root <= 91:
        lay.append(("oboe", 1, 0.7, 0.0, 0.02))
    if 50 <= root <= 91:
        lay.append(("clarinet", 2, 0.9, 5.0, 0.025))
    if 46 <= root <= 66:
        lay.append(("bassoon", 2, 0.8, 5.0, 0.025))
    if root < 50:
        lay.append(("bassclarinet", 1, 0.9, 0.0, 0.02))
        if root >= 34:
            lay.append(("bassoon", 2, 0.8, 5.0, 0.025))
    return lay


# name: (zone roots, description, layers(root) -> [(timbre, players, weight, spread ct, scatter s)], hall mix)
INSTRUMENTS = {
    "Flute": (span(60, 96), "concert flute, airy jet with chiff, warm amplitude vibrato", solo("flute"), 0.2),
    "AltoFlute": (span(55, 91), "alto flute in G, darker and breathier", solo("altoflute"), 0.2),
    "Piccolo": (span(74, 106), "piccolo, bright and pure, quick vibrato", solo("piccolo"), 0.2),
    "Recorder": (span(60, 96), "alto / soprano recorder, fipple chiff, straight tone", solo("recorder"), 0.16),
    "PanFlute": (span(55, 91), "pan pipes: stopped pipes (odd harmonics), very breathy, pitch rising into the note",
                 solo("panflute"), 0.22),
    "Oboe": (span(58, 91), "oboe, nasal double reed, ~1.1 kHz formant, expressive vibrato", solo("oboe"), 0.2),
    "EnglishHorn": (span(52, 84), "english horn (cor anglais), darker double reed", solo("englishhorn"), 0.2),
    "Clarinet": (span(50, 91), "B-flat clarinet, hollow odd harmonics low, straight classical tone",
                 solo("clarinet"), 0.2),
    "BassClarinet": (span(34, 77), "bass clarinet, woody and dark", solo("bassclarinet"), 0.2),
    "Bassoon": (span(34, 75), "bassoon, reedy ~470 Hz formant, light vibrato", solo("bassoon"), 0.2),
    "AltoSax": (span(49, 81), "alto saxophone, bright and singing, scooped attack", solo("altosax"), 0.16),
    "TenorSax": (span(44, 76), "tenor saxophone, warm and breathy", solo("tenorsax"), 0.16),
    "BaritoneSax": (span(36, 69), "baritone saxophone, deep and buzzy", solo("barisax"), 0.16),
    "FrenchHorn": (span(34, 77), "french horn, round and dark (hand in the bell), slow attack",
                   solo("horn"), 0.26),
    "Trumpet": (span(54, 84), "B-flat trumpet, bright brass with a blat, delayed light vibrato",
                solo("trumpet"), 0.2),
    "MutedTrumpet": (span(54, 84), "harmon-muted trumpet, thin buzzy nasal peak", solo("mutedtrumpet"), 0.18),
    "Trombone": (span(40, 72), "tenor trombone, broad and warm", solo("trombone"), 0.22),
    "Tuba": (span(28, 65), "tuba, deep and soft-edged", solo("tuba"), 0.22),
    "BrassSection": (span(34, 86), "brass section: trumpets, horns, trombones and tuba in unison by register",
                     brass_section, 0.28),
    "WoodwindEnsemble": (span(38, 94), "woodwind choir: flutes, oboe, clarinets, bassoons in unison by register",
                         woodwind_ensemble, 0.26),
}


def render_sustain(name, root):
    rng = random.Random(seed_for("wind:" + name, root))
    _, _, layers, wet = INSTRUMENTS[name]
    f = midi_hz(root)
    cycles = max(1, round(LOOP_TARGET * f))
    L = round(cycles * SR / f)
    Ls = L / SR
    f = cycles / Ls                                       # retuned by a hair so the loop closes exactly
    start = int(ATK * SR)
    n = start + L
    tb = [b * CTRL / SR for b in range((n + CTRL - 1) // CTRL)]
    mix = [0.0] * n
    for tname, players, w, spread, scatter in layers(root):
        y = render_layer(rng, tname, f, players, spread, scatter, Ls, n, start, tb, L)
        for i, v in enumerate(y):
            mix[i] += w * v
    return hall(mix, wet), start, L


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
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Wind"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(INSTRUMENTS)
    for nme in names:
        if nme not in INSTRUMENTS:
            raise SystemExit(f"unknown wind '{nme}' (have: {', '.join(INSTRUMENTS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(INSTRUMENTS[nme][0], start=1)]
    jobs.sort(key=lambda j: (j[0] not in ("BrassSection", "WoodwindEnsemble"), j[2]))   # slowest first
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs, chunksize=1)

    for nme in names:
        roots, desc = INSTRUMENTS[nme][0], INSTRUMENTS[nme][1]
        lines = [f"// {nme}: {desc}. Generated by tools/gen_winds.py.",
                 "// Tongued / breathed attack baked in, seamless sustain loop. Suggested amp envelope: attack 0, "
                 "sustain full, release ~0.25 s.",
                 "", "<group>"]
        for name, idx, root, fname, length, ls in sorted(r for r in results if r[0] == nme):
            lo = 0 if idx == 1 else root - 2
            hi = 127 if idx == len(roots) else root + 1
            lines.append(f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} offset=0 "
                         f"end={length - 1} loop_mode=loop_continuous loop_start={ls} loop_end={length - 1}")
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
