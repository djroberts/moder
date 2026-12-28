#!/usr/bin/env python3
"""Generate the original moder wavetables in presets/Wavetables/Moder (stdlib only, deterministic).

Each table is one .wav: 64 frames x 2048 samples, 32-bit float mono, with a Serum-style
'clm ' chunk ("<!>2048 ...") so loadWavetable() splits it into frames. Frames are computed
directly as single cycles (phase t in [0,1)); the engine band-limits them itself.
Every frame has its DC removed and is peak-normalised, so scanning keeps a steady level.

200 tables in eight folders (frame position p runs 0..1 across each table); see TABLES below:
  Basic      classic shapes and their morphs: bandwidth sweeps, sync, PWM, drawbars, ramps ...
  Synthesis  FM (ratios, feedback, 3-op), ring / AM, CZ phase distortion, resonant filters,
             formants, phaser, waveshapers, additive bells, spectral tilt ...
  Misc       maths and chaos: Mandelbrot rows, Lorenz / Rossler attractors, Collatz, pi digits,
             cellular automata, prime gaps, Bessel, Morse "MODER", zeta sums, Fibonacci word ...
  Growl      bass-music staples: feedback-FM growls, yoi / talker formants, wobble filters,
             reese, neuro folds, riddim clipped peaks, tearout crush, laser sync, mouth sweeps ...
  Digital    bytebeat / bitwise, Walsh, aliasing, quantise, polygon, chords, scrambles ...
  Acoustic   additive instrument models: strings, brass, reeds, plucks, mallets, bells, organ ...
  Evolving   pad motion: spectral walks / drift, moving peaks, phase spin, shimmer, nebula ...
  Hybrid     combined techniques: fold+FM, sync+PWM, ring, PD windows, crushed FM, vector mix ...

Usage: python3 tools/gen_wavetables.py [--out DIR] [Name ...]   (default: all tables; writes DIR/<Category>/<Name>.wav)
"""
import math
import multiprocessing
import random
import struct
import sys
from pathlib import Path

N = 2048
FRAMES = 64
TAU = 2 * math.pi
T = [i / N for i in range(N)]


def saw(t):
    return 2.0 * (t % 1.0) - 1.0


def tri(t):
    t %= 1.0
    return 4 * t - 1 if t < 0.5 else 3 - 4 * t


def pulse(t, w):
    return 1.0 if (t % 1.0) < w else -1.0


def lerp(a, b, x):
    return a + (b - a) * x


def additive(amps, phase=0.0):
    """amps: list of (harmonic, amplitude)."""
    out = [0.0] * N
    for h, a in amps:
        if a == 0 or h >= N // 2:
            continue
        w = TAU * h
        for i, t in enumerate(T):
            out[i] += a * math.sin(w * t + phase)
    return out


# --- frame generators: f(p) -> list of N samples -------------------------------------------

def shape_cycle(p):
    shapes = [lambda t: math.sin(TAU * t), tri, saw, lambda t: pulse(t, 0.5),
              lambda t: pulse(t, 0.08), lambda t: math.sin(TAU * t)]
    x = p * (len(shapes) - 1)
    k = min(int(x), len(shapes) - 2)
    f = x - k
    return [lerp(shapes[k](t), shapes[k + 1](t), f) for t in T]


def saw_to_square(p):
    return [saw(t) - p * saw(t + 0.5) for t in T]


def pulse_sweep(p):
    w = lerp(0.5, 0.01, p ** 0.7)
    return [pulse(t, w) for t in T]


def hard_sync(p):
    r = 1 + 8 * p
    return [saw(t * r) for t in T]


def octave_stack(p):
    amps = []
    for k in range(7):
        a = max(0.0, min(1.0, p * 7 - k + 1)) if k else 1.0
        amps.append((2 ** k, a / (1 + 0.3 * k)))
    return additive(amps)


VOWELS = [  # (F1, F2, F3) in harmonics of a ~110 Hz buzz
    (800, 1150, 2900), (400, 1600, 2700), (300, 2300, 3000), (450, 800, 2830), (325, 700, 2530)]


def vowels(p):
    x = p * (len(VOWELS) - 1)
    k = min(int(x), len(VOWELS) - 2)
    f = x - k
    fs = [lerp(a, b, f) / 110.0 for a, b in zip(VOWELS[k], VOWELS[k + 1])]
    amps = []
    for h in range(1, 60):
        a = sum(g * math.exp(-((h - c) / (0.6 + 0.08 * c)) ** 2) for c, g in zip(fs, (1.0, 0.6, 0.3)))
        amps.append((h, a / h ** 0.3))
    return additive(amps)


def phase_distort(p):
    res = 1 + 15 * p
    out = []
    for t in T:
        window = 1 - t  # saw-shaped amplitude window
        out.append(window * math.cos(TAU * ((res * t) % 1.0)))
    return out


def fm_index(p):
    idx = 10 * p ** 1.5
    return [math.sin(TAU * t + idx * math.sin(TAU * t)) for t in T]


def fm_bell(p):
    idx = 0.3 + 6 * p
    # carrier 2, modulator 7 over one table cycle = ratio 3.5 relative to the carrier
    return [math.sin(TAU * 2 * t + idx * math.sin(TAU * 7 * t)) for t in T]


def wavefolder(p):
    drive = 1 + 11 * p
    out = []
    for t in T:
        x = drive * math.sin(TAU * t) * 0.25 + 0.25
        out.append(tri(x))
    return out


def cheb(n, x):
    return math.cos(n * math.acos(max(-1.0, min(1.0, x))))


def chebyshev(p):
    x = p * 15
    k = min(int(x), 14)
    f = x - k
    return [lerp(cheb(k + 1, math.cos(TAU * t)), cheb(k + 2, math.cos(TAU * t)), f) for t in T]


def bit_crush(p):
    bits = lerp(8, 1, p)
    levels = 2 ** bits / 2
    hold = max(1, int(lerp(1, 128, p ** 2)))
    out = []
    for i in range(N):
        t = (i - i % hold) / N
        x = 0.6 * saw(t) + 0.4 * math.sin(TAU * t)
        out.append(round(x * levels) / levels)
    return out


def is_prime(n):
    return n > 1 and all(n % d for d in range(2, int(n ** 0.5) + 1))


def prime_sieve(p):
    sieves = [lambda h: True, lambda h: h % 2 == 1, is_prime, lambda h: h & (h - 1) == 0]
    x = p * (len(sieves) - 1)
    k = min(int(x), len(sieves) - 2)
    f = x - k
    amps = []
    for h in range(1, 128):
        a = lerp(1.0 if sieves[k](h) else 0.0, 1.0 if sieves[k + 1](h) else 0.0, f)
        amps.append((h, a / h ** 0.8))
    return additive(amps)


def comb_notch(p):
    spacing = 3 + 9 * p
    amps = [(h, (0.5 + 0.5 * math.cos(TAU * (h / spacing + p))) / h ** 0.5) for h in range(1, 200)]
    return additive(amps)


def weierstrass(p):
    a = lerp(0.35, 0.85, p)
    amps = []
    out = [0.0] * N
    for k in range(10):
        h = 2 ** k
        g = a ** k
        for i, t in enumerate(T):
            out[i] += g * math.cos(TAU * h * t)
    return out


def logistic(p):
    r = lerp(3.4, 4.0, p)
    x, pts = 0.4, []
    for _ in range(300):  # settle
        x = r * x * (1 - x)
    for _ in range(32):
        x = r * x * (1 - x)
        pts.append(2 * x - 1)
    out = []
    for t in T:  # periodic cosine interpolation between orbit points
        u = t * 32
        k = int(u)
        f = (1 - math.cos(math.pi * (u - k))) / 2
        out.append(lerp(pts[k], pts[(k + 1) % 32], f))
    return out


def gauss_train(p):
    n = 1 + int(round(23 * p))
    width = lerp(0.12, 0.012, p) / n ** 0.3
    out = []
    for t in T:
        s = 0.0
        for k in range(n):
            d = ((t - (k + 0.5) / n + 0.5) % 1.0) - 0.5
            s += (1 if k % 2 == 0 else -0.7) * math.exp(-(d / width) ** 2)
        out.append(s)
    return out


def epicycles(p):
    ratio = 1 + int(p * 11)  # gear ratio steps
    f = p * 11 - int(p * 11)
    out = []
    for t in T:
        a = math.cos(TAU * t) + 0.6 * math.cos(TAU * ratio * t + TAU * f)
        b = math.cos(TAU * t) + 0.6 * math.cos(TAU * (ratio + 1) * t + TAU * f)
        out.append(lerp(a, b, f) + 0.3 * math.sin(TAU * (2 * ratio + 1) * t) * f)
    return out


def tanh_drive(p):
    drive = 1 + 14 * p ** 1.3
    bias = 0.5 * p
    return [math.tanh(drive * (0.5 * saw(t) + 0.5 * math.sin(TAU * t) + bias)) for t in T]


def glitch_steps(p):
    patterns = []
    for k in range(5):
        rnd = random.Random(1000 + k)
        steps = 4 * 2 ** k
        patterns.append([rnd.uniform(-1, 1) for _ in range(steps)])
    x = p * 4
    k = min(int(x), 3)
    f = x - k
    a, b = patterns[k], patterns[k + 1]
    return [lerp(a[int(t * len(a))], b[int(t * len(b))], f) for t in T]


# --- shared helpers for the larger set ------------------------------------------------------

SIN = [math.sin(TAU * i / N) for i in range(N)]
COS = [math.cos(TAU * i / N) for i in range(N)]


def adds(amps, cos=False):
    """Fast additive via table lookup; amps: iterable of (harmonic, amplitude)."""
    tab = COS if cos else SIN
    out = [0.0] * N
    for h, a in amps:
        h = int(h)
        if a == 0 or h < 1 or h >= N // 2:
            continue
        j = 0
        for i in range(N):
            out[i] += a * tab[j]
            j = (j + h) % N
    return out


def keys(p, n):
    """Position p across n keyframes -> (index, fraction)."""
    x = p * (n - 1)
    k = min(int(x), n - 2)
    return k, x - k


def mix(a, b, f):
    return [lerp(x, y, f) for x, y in zip(a, b)]


def tf(fn):
    return [fn(t) for t in T]


def lp(h, cut, q):
    """2-pole lowpass magnitude at harmonic h."""
    r = h / max(cut, 0.5)
    return 1.0 / math.sqrt((1 - r * r) ** 2 + (r / q) ** 2)


def peak(h, c, w):
    return math.exp(-((h - c) / w) ** 2)


def drive(x, g):
    return [math.tanh(g * v) for v in x]


def fold(x, g):
    return [tri(g * v * 0.25 + 0.25) for v in x]


def norm(x):
    m = max(abs(v) for v in x) or 1.0
    return [v / m for v in x]


def crush(x, bits):
    lv = 2 ** bits / 2
    return [round(v * lv) / lv for v in x]


def loopfix(x):
    d = x[-1] - x[0]
    return [v - d * i / (N - 1) for i, v in enumerate(x)]


def steps(vals, smooth=0.0):
    """Step-hold a list of values across the cycle, optional cosine smoothing."""
    n = len(vals)
    out = []
    for t in T:
        u = t * n
        k = int(u) % n
        if smooth <= 0:
            out.append(vals[k])
        else:
            f = u - int(u)
            g = min(1.0, max(0.0, (f - (1 - smooth)) / smooth))
            g = (1 - math.cos(math.pi * g)) / 2
            out.append(lerp(vals[k], vals[(k + 1) % n], g))
    return out


VOW = {  # male (F1, F2, F3) Hz
    "a": (800, 1150, 2900), "e": (400, 1600, 2700), "i": (300, 2300, 3000), "o": (450, 800, 2830),
    "u": (325, 700, 2530), "w": (290, 610, 2150), "ae": (660, 1700, 2400), "er": (490, 1350, 1690)}
FVOW = {"a": (850, 1220, 2810), "e": (610, 1900, 2550), "i": (310, 2790, 3310), "o": (590, 880, 2540),
        "u": (370, 950, 2670)}


def formant(seq, p, base=110.0, H=96, odd=False, q=0.6, gains=(1.0, 0.55, 0.3), table=VOW):
    k, f = keys(p, len(seq))
    fs = [lerp(a, b, f) / base for a, b in zip(table[seq[k]], table[seq[k + 1]])]
    amps = []
    for h in range(1, H):
        if odd and h % 2 == 0:
            continue
        a = sum(g * math.exp(-((h - c) / (q + 0.08 * c)) ** 2) for c, g in zip(fs, gains))
        amps.append((h, (a + 0.02) / h ** 0.3))
    return adds(amps)


def saw_lp(cut, q, H=128, odd=False):
    return adds((h, lp(h, cut, q) / h) for h in range(1, H) if not (odd and h % 2 == 0))


def fb_fm(beta, ratio=1, idx=0.0):
    """Feedback-FM operator (2 cycles iterated, second kept)."""
    y, out = 0.0, []
    for rep in range(2):
        for t in T:
            y = math.sin(TAU * t + beta * y + idx * math.sin(TAU * ratio * t))
            if rep:
                out.append(y)
    return out


def sweep(p, a, b, curve=1.0):
    return lerp(a, b, p ** curve)


def updown(p):
    return 0.5 - 0.5 * math.cos(TAU * p)


# --- Basic ----------------------------------------------------------------------------------

def saw_bandwidth(p):
    n = 1 + 127 * p ** 2
    return adds((h, min(1.0, n - h + 1) / h) for h in range(1, int(n) + 2))


def square_bandwidth(p):
    n = 1 + 127 * p ** 2
    return adds((h, min(1.0, n - h + 1) / h) for h in range(1, int(n) + 2, 2))


def tri_bandwidth(p):
    n = 1 + 63 * p ** 2
    return adds((h, min(1.0, n - h + 1) * (-1) ** (h // 2) / h ** 2) for h in range(1, int(n) + 2, 2))


def harmonic_scan(p):
    x = p * 31
    k = min(int(x), 30)
    f = x - k
    return adds([(1, 0.3), (k + 2, 1 - f), (k + 3, f)])


def sine_to_saw(p):
    return adds((h, p ** (h - 1) / h) for h in range(1, 128))


def tri_to_square(p):
    return tf(lambda t: lerp(tri(t), pulse(t, 0.5), p))


def rounded_saw(p):
    k = sweep(p, 30, 0.5)
    return tf(lambda t: 1 - 2 * (1 - math.exp(-k * (1 - t))) / (1 - math.exp(-k)) if t > 0 else -1)


def soft_square(p):
    k = sweep(p, 1, 60, 2)
    return tf(lambda t: math.tanh(k * math.sin(TAU * t)))


def trapezoid(p):
    k = sweep(p, 1, 25, 1.5)
    return tf(lambda t: max(-1.0, min(1.0, k * tri(t))))


def rectify(p):
    k, f = keys(p, 3)
    shapes = [lambda t: math.sin(TAU * t), lambda t: max(0.0, math.sin(TAU * t)), lambda t: abs(math.sin(TAU * t))]
    return mix(tf(shapes[k]), tf(shapes[k + 1]), f)


def staircase(p):
    n = 2 + int(14 * p)
    return tf(lambda t: math.floor(t * n) / (n - 1) * 2 - 1)


def double_saw(p):
    d = 0.5 * p
    return tf(lambda t: saw(t) + saw(t + d))


DRAWBARS = ["888000000", "800000888", "888888888", "008080800", "868000006", "800008008", "080808080",
            "888800000"]


def drawbars(p):
    ratios = [0.5, 1.5, 1, 2, 3, 4, 5, 6, 8]  # 16' 5 1/3' 8' ... in units of the 8' -> use x2 harmonics
    k, f = keys(p, len(DRAWBARS))

    def reg(s):
        return adds((int(r * 2), int(c) / 8) for r, c in zip(ratios, s))
    return mix(reg(DRAWBARS[k]), reg(DRAWBARS[k + 1]), f)


def sync_square(p):
    r = 1 + 8 * p
    return tf(lambda t: pulse(t * r, 0.5))


def sync_triangle(p):
    r = 1 + 8 * p
    return tf(lambda t: tri(t * r))


def spike(p):
    k = sweep(p, 1, 80, 2)
    return tf(lambda t: math.exp(-k * t) * 2 - 1)


def power_ramp(p):
    e = 2 ** sweep(p, -2.5, 2.5)
    return tf(lambda t: 2 * t ** e - 1)


def skew_triangle(p):
    c = sweep(p, 0.5, 0.995)
    return tf(lambda t: -1 + 2 * t / c if t < c else 1 - 2 * (t - c) / (1 - c))


def pulse_pair(p):
    g = sweep(p, 0.05, 0.45)
    return tf(lambda t: 1.0 if (t % 1) < 0.05 or 0.05 + g <= (t % 1) < 0.1 + g else -0.2)


# --- Synthesis ------------------------------------------------------------------------------

def fm_ratio2(p):
    i = sweep(p, 0, 8, 1.5)
    return tf(lambda t: math.sin(TAU * t + i * math.sin(TAU * 2 * t)))


def fm_ratio_sweep(p):
    x = p * 7
    k = min(int(x), 6)
    f = x - k
    a = tf(lambda t: math.sin(TAU * t + 2 * math.sin(TAU * (k + 1) * t)))
    b = tf(lambda t: math.sin(TAU * t + 2 * math.sin(TAU * (k + 2) * t)))
    return mix(a, b, f)


def fm_feedback(p):
    return fb_fm(sweep(p, 0, 1.7))


def fm_3op(p):
    a, b = sweep(p, 0, 4), sweep(p, 0, 3, 2)
    return tf(lambda t: math.sin(TAU * t + a * math.sin(TAU * 3 * t + b * math.sin(TAU * 5 * t))))


def ring_mod(p):
    x = p * 15
    k = min(int(x), 14)
    f = x - k
    return mix(tf(lambda t: math.sin(TAU * t) * math.sin(TAU * (k + 1) * t)),
               tf(lambda t: math.sin(TAU * t) * math.sin(TAU * (k + 2) * t)), f)


def am_sidebands(p):
    m = sweep(p, 0, 1)
    return tf(lambda t: (1 + m * math.sin(TAU * t)) * math.sin(TAU * 8 * t) + 0.5 * math.sin(TAU * t))


def cz_saw(p):
    d = sweep(p, 0.5, 0.01)
    return tf(lambda t: math.cos(math.pi * (t / d if t < d else 1 + (t - d) / (1 - d))))


def cz_pulse(p):
    d = sweep(p, 0.5, 0.02)

    def ph(t):
        t = (t * 2) % 1
        return t / d * 0.5 if t < d else 0.5 + 0.5 * (t - d) / (1 - d)
    return tf(lambda t: math.cos(TAU * ph(t)) * (1 if t < 0.5 else -1))


def reso_saw(p):
    return saw_lp(sweep(p, 1.5, 48, 1.5), 8)


def reso_square(p):
    return saw_lp(sweep(p, 1.5, 48, 1.5), 8, odd=True)


def female_vowels(p):
    return formant("aeiou", p, base=220, H=48, table=FVOW)


def choir(p):
    return formant("aoua", p, base=150, H=64, q=0.9)


def phaser(p):
    return adds((h, (0.3 + 0.7 * abs(math.cos(math.pi * h / sweep(p, 24, 3)))) / h) for h in range(1, 128))


def sync_fm(p):
    r = 1 + 6 * p
    return tf(lambda t: math.sin(TAU * r * t + 2 * p * math.sin(TAU * t)) * (1 - t))


def additive_bell(p):
    parts = [(1, 1), (2, 0.6), (5, 0.5), (7, 0.4), (11, 0.35), (13, 0.3), (17, 0.25), (23, 0.2)]
    return adds((h, a * (1 if h == 1 else p ** (0.3 + i * 0.25))) for i, (h, a) in enumerate(parts))


def poly_shaper(p):
    a = p
    return tf(lambda t: (lambda s: (1 - a) * (1.5 * s - 0.5 * s ** 3) + a * (s ** 5 * 4 - s ** 3 * 3))(math.sin(TAU * t)))


def sinc_pulse(p):
    w = sweep(p, 2, 120, 1.5)
    return tf(lambda t: (lambda x: math.sin(w * x) / (w * x) if x else 1.0)((t - 0.5) * math.pi))


def spectral_tilt(p):
    k = sweep(p, 2.5, 0)
    return adds((h, h ** -k) for h in range(1, 256))


def saw_stack(p):
    return tf(lambda t: saw(t) + 0.7 * saw(2 * t + p) + 0.5 * saw(3 * t + 2 * p) + 0.35 * saw(4 * t + 3 * p))


# --- Misc -----------------------------------------------------------------------------------

def mandelbrot(p):
    y = sweep(p, 0.0, 1.1)
    out = []
    for i in range(N):
        cx, cy = lerp(-2.0, 0.6, i / N), y
        zx = zy = 0.0
        n = 0
        while n < 48 and zx * zx + zy * zy < 16:
            zx, zy = zx * zx - zy * zy + cx, 2 * zx * zy + cy
            n += 1
        out.append(n if n == 48 else n - math.log2(max(1e-9, math.log(max(1.0001, zx * zx + zy * zy)) / 2)))
    return loopfix(out)


def attractor(p, fn, state, dt, length):
    s = state
    for _ in range(2000):
        s = fn(s, dt)
    total = int(N * length)
    xs = []
    for _ in range(total):
        s = fn(s, dt)
        xs.append(s[0])
    return loopfix([xs[int(i * total / N)] for i in range(N)])


def lorenz_step(s, dt):
    x, y, z = s
    return (x + dt * 10 * (y - x), y + dt * (x * (28 - z) - y), z + dt * (x * y - 8 / 3 * z))


def rossler_step(s, dt):
    x, y, z = s
    return (x + dt * (-y - z), y + dt * (x + 0.2 * y), z + dt * (0.2 + z * (x - 5.7)))


def lorenz(p):
    return attractor(p, lorenz_step, (1.0, 1.0, 1.0), 0.002, sweep(p, 0.3, 4))


def rossler(p):
    return attractor(p, rossler_step, (1.0, 0.0, 0.0), 0.01, sweep(p, 0.6, 6))


def collatz(p):
    n = 27 + int(p * 60)
    seq = [n]
    while n != 1 and len(seq) < 128:
        n = n // 2 if n % 2 == 0 else 3 * n + 1
        seq.append(n)
    m = max(seq)
    return steps([math.log(v) / math.log(m) * 2 - 1 for v in seq], 0.3)


PI = "31415926535897932384626433832795028841971693993751058209749445923078164062862089986280348253421170679"


def pi_digits(p):
    off = int(p * 60)
    return steps([int(c) / 4.5 - 1 for c in PI[off:off + 24]], 0.15)


def thue_morse(p):
    n = 8 + int(p * 56)
    return steps([1.0 if bin(i).count("1") % 2 else -1.0 for i in range(n)], 0.1)


def automaton(rule, p, cells=64):
    row = [0] * cells
    row[cells // 2] = 1
    for _ in range(int(p * 63)):
        row = [(rule >> (row[(i - 1) % cells] * 4 + row[i] * 2 + row[(i + 1) % cells])) & 1 for i in range(cells)]
    return steps([v * 2 - 1.0 for v in row], 0.2)


def rule30(p):
    return automaton(30, p)


def rule110(p):
    return automaton(110, p)


def prime_gaps(p):
    ps = [n for n in range(2, 4000) if is_prime(n)]
    off = int(p * 400)
    gaps = [b - a for a, b in zip(ps[off:off + 33], ps[off + 1:off + 34])]
    m = max(gaps)
    return steps([g / m * 2 - 1 for g in gaps], 0.4)


def value_noise(p):
    rnd = random.Random(7)
    out = [0.0] * N
    octaves = 1 + int(p * 7)
    for o in range(octaves):
        n = 4 * 2 ** o
        pts = [rnd.uniform(-1, 1) for _ in range(n)]
        layer = steps(pts, 1.0)
        for i in range(N):
            out[i] += layer[i] * 0.6 ** o
    return out


def bessel(n, x):
    return sum(math.cos(n * th - x * math.sin(th)) for th in [math.pi * (k + 0.5) / 64 for k in range(64)]) / 64


def bessel_tab(p):
    n = sweep(p, 0, 8)
    xs = [bessel(n, 40 * t) for t in T[::8]]
    return loopfix([lerp(xs[i // 8], xs[min(i // 8 + 1, len(xs) - 1)], (i % 8) / 8) for i in range(N)])


def heartbeat(p):
    s = sweep(p, 1, 4)
    parts = [(0.15, 0.1, 0.025), (0.3, -0.15, 0.008), (0.33, 1.0, 0.01), (0.36, -0.3, 0.01), (0.6, 0.3, 0.05)]

    def f(t):
        return sum(a * math.exp(-(((t - c + 0.5) % 1 - 0.5) / (w / s)) ** 2) for c, a, w in parts)
    return tf(f)


MORSE = "-- --- -.. . .-."  # MODER


def morse(p):
    bits = []
    for c in MORSE:
        bits += {"-": [1, 1, 1, 0], ".": [1, 0], " ": [0, 0]}[c]
    gate = steps([float(b) for b in bits], 0.2)
    h = 4 + int(p * 28)
    return [g * SIN[(h * i) % N] + 0.2 * SIN[i] for i, g in enumerate(gate)]


def nested_saw(p):
    a, m = sweep(p, 0, 1.5), 1 + int(p * 6)
    return tf(lambda t: saw(t + a * saw(m * t)))


def zeta(p):
    return adds((n, n ** -0.6 * math.cos(math.log(n) * p * 25)) for n in range(1, 200))


def sierpinski(p):
    row = [1]
    for _ in range(8 + int(p * 55)):
        row = [1] + [(a + b) % 2 for a, b in zip(row, row[1:])] + [1]
    pad = (80 - len(row)) // 2  # fixed width, centred: an all-ones row stays a pulse, not DC
    return steps([v * 2 - 1.0 for v in [0] * pad + row + [0] * (80 - len(row) - pad)], 0.1)


def fib_word(p):
    a, b = "0", "01"
    while len(b) < 200:
        a, b = b, b + a
    n = 8 + int(p * 80)
    return steps([1.0 if c == "1" else -1.0 for c in b[:n]], 0.25)


# --- Growl ----------------------------------------------------------------------------------

def growl_fm(p):
    return drive(fb_fm(sweep(p, 0.3, 1.8), 2, sweep(p, 0, 3)), 3)


def growl_fold(p):
    return fold(tf(lambda t: 0.7 * saw(t) + 0.3 * math.sin(TAU * t)), sweep(p, 1, 10))


def yoi(p):
    return drive(formant("oi", p, base=80, H=128, q=0.5), 2.5)


def yoi_yoi(p):
    return drive(formant("oiuio", p, base=80, H=128, q=0.5), 4)


def wobble_lp(p):
    return drive(saw_lp(1.5 + 50 * updown(p), 4), 2)


def wobble_square(p):
    return drive(saw_lp(1.5 + 50 * updown(p), 5, odd=True), 2)


def reese(p):
    return drive(tf(lambda t: saw(t) + saw(t + 0.5 * p) - 0.6 * saw(2 * t + 0.3 * p)), 1.5 + 2 * p)


def talker(p):
    return drive(formant("aou", p, base=70, H=128, q=0.4), 3)


def screech(p):
    r = 3 + 8 * p
    return drive(mix(tf(lambda t: saw(r * t) * (1 - t)), formant("ii", p, base=100), 0.5), 3)


def neuro_fm(p):
    i = sweep(p, 0.5, 9)
    return fold(tf(lambda t: math.sin(TAU * t + i * math.sin(TAU * 2 * t))), 1 + 3 * p)


def laser_sync(p):
    r = 1 + 15 * p ** 1.5
    return drive(tf(lambda t: saw(r * t) + 0.5 * math.sin(TAU * t)), 4)


def dirty_crush(p):
    return crush(drive(tf(lambda t: math.sin(TAU * t + 3 * p * math.sin(TAU * 3 * t))), 3), sweep(p, 6, 2))


def snarl(p):
    fm = fb_fm(sweep(p, 0, 1.5), 1, 0)
    return drive([0.6 * f + 0.4 * pulse(t, 0.3) for f, t in zip(fm, T)], 4)


def gnarl(p):
    return fold(adds((h, (0.2 + 0.8 * abs(math.cos(math.pi * h * (0.1 + 0.4 * p)))) / h) for h in range(1, 96)), 4)


def brostep(p):
    notch = 4 + 40 * p
    x = adds((h, (1 - 0.95 * peak(h, notch, notch * 0.25)) / h) for h in range(1, 128))
    x = norm(x)
    return [max(-0.6, min(0.6, 2.5 * v)) for v in x]


def riddim(p):
    c = 3 + 25 * p
    x = norm(adds((h, (0.3 + 3 * peak(h, c, 1.5)) / h) for h in range(1, 96, 2)))
    return [max(-0.5, min(0.5, 2 * v)) for v in x]


def metal_growl(p):
    return drive(tf(lambda t: math.sin(TAU * 5 * t + sweep(p, 0, 6) * math.sin(TAU * 7 * t)) + 0.6 * math.sin(TAU * t)), 2)


def squelch(p):
    return drive(saw_lp(sweep(p, 2, 60, 2), 20), 1.5)


def ripper(p):
    d = sweep(p, 0.5, 0.03)
    return fold(tf(lambda t: math.cos(math.pi * (t / d if t < d else 1 + (t - d) / (1 - d)))), 1 + 6 * p)


def tearout(p):
    return crush(fold(fb_fm(1.2, 3, sweep(p, 0, 4)), 2 + 3 * p), 4)


def vowel_growl(p):
    return fold(formant("aeo", p, base=75, H=128, q=0.5), 2 + 4 * p)


def hoover(p):
    w = sweep(p, 0.5, 0.15)
    return drive(tf(lambda t: saw(t) + 0.8 * saw(2 * t + 0.25) + pulse(t, w) * 0.7 + 0.4 * saw(3 * t + p)), 1.2)


def wub(p):
    return drive(adds((h, (1 if h == 1 else p ** (h * 0.4) / h)) for h in range(1, 64)), sweep(p, 1, 6))


def zap(p):
    r = sweep(p, 16, 1, 0.5)
    return drive(tf(lambda t: saw(r * t) * (1 - t) ** 2 + 0.6 * math.sin(TAU * t)), 2)


def mouth(p):
    return drive(formant("wuoaeiea", p, base=65, H=160, q=0.45), sweep(p, 2, 5))


# --- Digital --------------------------------------------------------------------------------

def bytes_wave(vals):
    return [v / 127.5 - 1 for v in vals]


def bit_xor(p):
    m = 1 + int(p * 15)
    return steps(bytes_wave([((j * (m + 1)) ^ j) & 255 for j in range(256)]))


def bit_and(p):
    s = 1 + int(p * 6)
    return steps(bytes_wave([(j * ((j >> 5) | (j >> s))) & 255 for j in range(256)]))


def byte_beat(p):
    o = int(p * 63) * 256
    return steps(bytes_wave([(t * (((t >> 9) | (t >> 13)) & 25 | 3)) & 255 for t in range(o, o + 256)]))


def downsample(p):
    hold = max(1, int(sweep(p, 1, 256, 2)))
    return [math.sin(TAU * (i - i % hold) / N) * 0.6 + 0.4 * saw((i - i % hold) / N * 3) for i in range(N)]


def alias_saw(p):
    r = 1 + int(p * 15)
    q = 32
    return tf(lambda t: saw(math.floor(t * q) / q * r))


def walsh(k, t):
    i = int(t * 64) % 64
    return -1.0 if bin(k & i).count("1") % 2 else 1.0  # Hadamard row k (k < 64)


def walsh_scan(p):
    k, f = keys(p, 32)
    return mix(tf(lambda t: walsh(k + 1, t)), tf(lambda t: walsh(k + 2, t)), f)


def walsh_stack(p):
    n = 1 + int(p * 31)
    return tf(lambda t: sum(walsh(k, t) / k for k in range(1, n + 1)))


def pwm_stack(p):
    w = sweep(p, 0.5, 0.05)
    return tf(lambda t: pulse(t, w) + 0.6 * pulse(2 * t, 1 - w) + 0.4 * pulse(4 * t, w))


def quantize(p):
    lv = int(sweep(p, 32, 2))
    return tf(lambda t: round(math.sin(TAU * t) * lv) / lv)


def gray_steps(p):
    bits = 3 + int(p * 4)
    n = 2 ** bits
    return steps([(i ^ (i >> 1)) / (n - 1) * 2 - 1 for i in range(n)], 0.05)


def hard_switch(p):
    k = min(int(p * 8), 7)
    rnd = random.Random(500 + k)
    return adds((h, rnd.random() ** 2 / h ** 0.5) for h in range(1, 48))


def pulse_train(p):
    n = 1 + int(p * 15)
    return tf(lambda t: 1.0 if (t * n) % 1 < 0.12 else -0.1)


def polygon(p):
    n = sweep(p, 3, 12)

    def f(t):
        a = TAU * t
        seg = TAU / n
        r = math.cos(math.pi / n) / math.cos((a % seg) - seg / 2)
        return r * math.cos(a)
    return tf(f)


def modulo_wrap(p):
    k = sweep(p, 1, 6)
    return tf(lambda t: ((k * t) % 1) * 2 - 1 + 0.5 * math.sin(TAU * t))


def bit_flip(p):
    b = int(p * 7)
    return [(((int((math.sin(TAU * t) + 0.5 * saw(t)) * 80 + 128) & 255) ^ (1 << b)) - 128) / 128 for t in T]


def digi_formant(p):
    return crush(norm(formant("aiuoe", p, base=120, H=64, odd=True)), 4)


def chord_square(p):
    chords = [(4, 5, 6), (10, 12, 15), (4, 5, 6, 7), (8, 10, 12, 15), (6, 8, 9)]
    k, f = keys(p, len(chords))

    def ch(c):
        return tf(lambda t: sum(pulse(r * t, 0.5) for r in c))
    return mix(ch(chords[k]), ch(chords[k + 1]), f)


def chord_saw(p):
    chords = [(2, 3), (4, 5, 6), (10, 12, 15), (4, 5, 6, 8), (6, 7, 9)]
    k, f = keys(p, len(chords))

    def ch(c):
        return tf(lambda t: sum(saw(r * t) for r in c))
    return mix(ch(chords[k]), ch(chords[k + 1]), f)


def interleave(p):
    block = max(1, int(sweep(p, 512, 4, 0.5)))
    return [SIN[i] if (i // block) % 2 == 0 else saw(i / N) for i in range(N)]


def phase_scramble(p):
    rnd = random.Random(11)
    ph = [rnd.uniform(0, TAU) for _ in range(96)]
    return tf(lambda t: sum(math.sin(TAU * h * t + p * ph[h]) / h for h in range(1, 64)))


def mirror_saw(p):
    n = 1 + int(p * 7)
    return tf(lambda t: saw(t * n) * (1 if int(t * n) % 2 == 0 else -1))


def stutter(p):
    n = 1 + int(p * 11)
    return tf(lambda t: math.sin(TAU * ((t * n) % 1) ** 1.5) * (1 - 0.3 * int(t * n) / n))


def pixel(p):
    rnd = random.Random(23)
    pts = [rnd.uniform(-1, 1) for _ in range(16)]
    return steps(pts, sweep(p, 1.0, 0.0))


def scramble(p):
    rnd = random.Random(31)
    order = list(range(16))
    rnd.shuffle(order)
    n = int(p * 16)
    src = tf(lambda t: saw(t) * 0.7 + 0.5 * math.sin(TAU * 3 * t))
    seg = N // 16
    out = []
    for s in range(16):
        o = order[s] if s < n else s
        out += src[o * seg:(o + 1) * seg]
    return out


# --- Acoustic -------------------------------------------------------------------------------

def body(h, peaks):
    return 1 + sum(g * peak(h, c, w) for c, g, w in peaks)


def strings(p):
    b = sweep(p, 6, 60)
    return adds((h, math.exp(-h / b) * body(h, [(3, 1.5, 1.2), (9, 1, 2), (22, 0.7, 4)]) / h ** 0.8) for h in range(1, 128))


def brass(p):
    b = sweep(p, 1.5, 30, 1.5)
    return adds((h, math.exp(-((h - 1) / b)) * (1 + 0.6 * peak(h, 1.3 * b, b)) / h ** 0.3) for h in range(1, 96))


def flute(p):
    rnd = random.Random(3)
    return adds([(1, 1), (2, 0.25 + 0.3 * p), (3, 0.1 + 0.2 * p)] +
                [(h, 0.015 * rnd.random() * (1 + 3 * p)) for h in range(4, 40)])


def clarinet(p):
    return adds((h, (1 if h % 2 else p * 0.6) * math.exp(-h / 18) / h ** 0.7) for h in range(1, 64))


def oboe(p):
    c = sweep(p, 4, 14)
    return adds((h, (0.15 + peak(h, c, 3)) / h ** 0.2) for h in range(1, 64))


def pluck_pos(pos, tilt):
    return adds((h, abs(math.sin(math.pi * h * pos)) / h ** tilt) for h in range(1, 128))


def pluck(p):
    return pluck_pos(sweep(p, 0.5, 0.04), 2)


def pluck_bright(p):
    return pluck_pos(sweep(p, 0.5, 0.04), 1)


def hammer(p):
    return adds((h, abs(math.sin(math.pi * h / 7)) * math.exp(-h / sweep(p, 4, 40)) / h) for h in range(1, 128))


def organ_pipe(p):
    k, f = keys(p, 3)
    regs = [[(1, 1), (2, 0.15), (3, 0.05)], [(1, 1), (2, 0.5), (3, 0.3), (4, 0.2), (5, 0.1), (6, 0.08)],
            [(h, 1 / h ** 0.5) for h in range(1, 40, 2)] + [(h, 0.2 / h) for h in range(2, 40, 2)]]
    return mix(adds(regs[k]), adds(regs[k + 1]), f)


def mallet(parts, p):
    return adds((h, a * (1 if i == 0 else p ** (0.5 * i))) for i, (h, a) in enumerate(parts))


def marimba(p):
    return mallet([(1, 1), (4, 0.6), (10, 0.3), (19, 0.12)], p)


def vibes(p):
    return mallet([(1, 1), (4, 0.8), (10, 0.5), (17, 0.3), (26, 0.15)], p)


def glock(p):
    return mallet([(2, 1), (5, 0.8), (11, 0.6), (18, 0.4), (27, 0.25)], p)


def kalimba(p):
    return mallet([(1, 1), (6, 0.5), (15, 0.3), (28, 0.15)], p)


def tubular(p):
    return mallet([(4, 1), (10, 0.8), (15, 0.6), (21, 0.4), (28, 0.3), (36, 0.2)], p)


def steel_drum(p):
    return mallet([(1, 1), (2, 0.9), (3, 0.6), (4, 0.4), (6, 0.3), (8, 0.2)], p)


def glass_bow(p):
    return adds([(1, 1), (3, 0.3 * p), (5, 0.15 * p ** 2), (2, 0.1)])


def harpsichord(p):
    return pluck_pos(sweep(p, 0.12, 0.03), 0.7)


def guitar_body(p):
    pos = sweep(p, 0.3, 0.08)
    return adds((h, abs(math.sin(math.pi * h * pos)) * body(h, [(2, 1.5, 1), (5, 1, 1.5), (12, 0.8, 3)]) / h ** 1.3)
                for h in range(1, 128))


def bass_pick(p):
    return pluck_pos(sweep(p, 0.25, 0.06), sweep(p, 2.2, 1.4))


def buzz_bridge(p):
    c = sweep(p, 6, 40)
    return adds((h, (0.2 + peak(h, c, c * 0.4) + 0.5 * peak(h, c * 2, c * 0.5)) / h ** 0.6) for h in range(1, 128))


def reed(p):
    return drive(tf(lambda t: pulse(t, sweep(p, 0.45, 0.2)) * 0.7 + saw(t) * 0.3), 1.5)


def sax(p):
    return formant("oaeao", p, base=180, H=64, q=1.2, gains=(1, 0.8, 0.4))


def muted_horn(p):
    c = 2 + 20 * updown(p)
    return adds((h, math.exp(-h / 30) * (0.1 + peak(h, c, 2)) ) for h in range(1, 64))


def whistle(p):
    return adds([(1, 1), (2, 0.05 + 0.1 * p), (3, 0.03 * p)])


def cello(p):
    b = sweep(p, 8, 40)
    return adds((h, math.exp(-h / b) * body(h, [(2, 1.2, 0.8), (4, 0.8, 1.5), (7, 1, 2)]) / h) for h in range(1, 128))


# --- Evolving -------------------------------------------------------------------------------

PHI = (1 + 5 ** 0.5) / 2


def shimmer(p):
    return adds((h, (0.5 + 0.5 * math.sin(TAU * (p + h * 0.07))) / h ** 0.7) for h in range(1, 96))


def spectra(seed, n, H, tilt):
    rnd = random.Random(seed)
    return [[rnd.random() ** 2 / h ** tilt for h in range(1, H)] for _ in range(n)]


def spectral_walk(p):
    sp = spectra(41, 6, 64, 0.6)
    k, f = keys(p, len(sp))
    return adds((h, lerp(sp[k][h - 1], sp[k + 1][h - 1], f)) for h in range(1, 64))


def drift(p):
    sp = spectra(77, 9, 48, 1.0)
    k, f = keys(p, len(sp))
    f = (1 - math.cos(math.pi * f)) / 2
    return adds((h, lerp(sp[k][h - 1], sp[k + 1][h - 1], f)) for h in range(1, 48))


def breathing(p):
    return saw_lp(2 + 24 * updown(p), 1.2)


def unison(p):
    offs = [0, 0.13, 0.29, 0.47, 0.61, 0.83, 0.91]
    return tf(lambda t: sum(saw(t + p * o) for o in offs))


def galaxy(p):
    return adds((h, (0.5 + 0.5 * math.cos(TAU * (h * PHI + p))) / h ** 0.8) for h in range(1, 128))


def aurora(p):
    c, w = sweep(p, 2, 60), sweep(p, 1.5, 12)
    return adds([(1, 0.5)] + [(h, peak(h, c, w) / h ** 0.2) for h in range(2, 128)])


def twin_peaks(p):
    a, b = sweep(p, 3, 40), sweep(p, 40, 3)
    return adds([(1, 0.6)] + [(h, (peak(h, a, 2.5) + peak(h, b, 2.5)) / h ** 0.3) for h in range(2, 96)])


def odd_even(p):
    return adds((h, (1 - p if h % 2 else p) / h ** 0.8 if h > 1 else 1) for h in range(1, 96))


def overtones(p):
    n = 1 + 31 * p
    return adds((h, min(1.0, max(0.0, n - h + 1)) / h ** 0.5) for h in range(1, 34))


def sub_steps(p):
    k = 1 + int(p * 7)
    return adds([(1, 1)] + [(h, 1 / h ** 0.7) for h in range(k + 1, 96, k)])


def blur(p):
    w = sweep(p, 0.3, 8)
    base = [(1, 1), (3, 0.6), (7, 0.5), (12, 0.4), (20, 0.3), (33, 0.2)]
    return adds((h, sum(a * peak(h, c, w) for c, a in base)) for h in range(1, 64))


def comb_glide(p):
    return adds((h, (0.5 + 0.5 * math.cos(TAU * (h / 6 + 2 * p))) / h ** 0.6) for h in range(1, 160))


def glass_pad(p):
    return adds([(1, 1), (2, 0.6), (4, 0.4 * p + 0.1), (8, 0.3 * p), (7, 0.2 * p ** 2), (16, 0.15 * p ** 2)])


def warm_pad(p):
    return saw_lp(sweep(p, 2, 20), 1.8)


def phase_spin(p):
    return tf(lambda t: sum(math.sin(TAU * h * t + TAU * p * h * h * 0.05) / h for h in range(1, 40)))


def dispersion(p):
    return tf(lambda t: sum(math.sin(TAU * h * t + p * 12 * math.sqrt(h)) / h ** 1.2 for h in range(1, 64)))


def dream_vowels(p):
    return formant("uoaoeiu", p, base=200, H=48, q=0.3, gains=(1, 0.4, 0.15))


def tidal(p):
    a = 1.2 * updown(p)
    return tf(lambda t: math.sin(TAU * t + a * math.sin(TAU * 2 * t + TAU * p)))


def crystal(p):
    ps = [h for h in range(5, 80) if is_prime(h)]
    return adds([(1, 1)] + [(h, p ** (i * 0.15) * 0.5 / (i + 1) ** 0.5) for i, h in enumerate(ps)])


def nebula(p):
    rnd = random.Random(99)
    ph = [rnd.uniform(0, TAU) for _ in range(160)]
    c = sweep(p, 4, 80)
    out = [0.0] * N
    for h in range(1, 160):
        a = peak(h, c, c * 0.35) / h ** 0.3
        if a < 1e-4:
            continue
        for i, t in enumerate(T):
            out[i] += a * math.sin(TAU * h * t + ph[h])
    return out


def lullaby(p):
    return adds([(1, 1), (2, 0.4 + 0.3 * math.sin(TAU * p)), (3, 0.3 * updown(p)), (4, 0.15 * p)])


def fractal_adds(p):
    a = sweep(p, 0.3, 0.8)
    return adds((h, a ** (bin(h).count("1") + math.log2(h))) for h in range(1, 256))


def spiral(p):
    k = sweep(p, 1, 8)
    return loopfix(tf(lambda t: (1 - t) * math.cos(TAU * t * k) + t * math.cos(TAU * t * round(k))))


def fifths(p):
    return adds((h, (1 if h & (h - 1) == 0 else (0.7 * p if h % 3 == 0 else 0.25 * p ** 2)) / h ** 0.5)
                for h in range(1, 96))


# --- Hybrid ---------------------------------------------------------------------------------

def fold_fm(p):
    return fold(tf(lambda t: math.sin(TAU * t + 2 * math.sin(TAU * 3 * t))), sweep(p, 1, 6))


def sync_pwm(p):
    r, w = 1 + 5 * p, sweep(p, 0.5, 0.15)
    return tf(lambda t: pulse(r * t, w))


def ring_saw(p):
    k = 1 + int(p * 12)
    return tf(lambda t: saw(t) * math.sin(TAU * k * t) + 0.3 * saw(t))


def am_square(p):
    k = 2 + int(p * 14)
    return tf(lambda t: pulse(t, 0.5) * (0.6 + 0.4 * math.sin(TAU * k * t)))


def pd_tri_window(p):
    r = 1 + 12 * p
    return tf(lambda t: (1 - abs(2 * t - 1)) * math.cos(TAU * ((r * t) % 1)))


def pd_trap_window(p):
    r = 1 + 12 * p
    return tf(lambda t: min(1.0, 4 * min(t, 1 - t)) * math.cos(TAU * ((r * t) % 1)))


def fm_square(p):
    i = sweep(p, 0, 3)
    return tf(lambda t: math.sin(TAU * t + i * pulse(2 * t, 0.5)))


def fm_saw(p):
    i = sweep(p, 0, 4)
    return tf(lambda t: math.sin(TAU * t + i * tri(3 * t)))


def tanh_fm(p):
    return drive(tf(lambda t: math.sin(TAU * t + 3 * p * math.sin(TAU * t))), sweep(p, 1, 8))


def fold_sync(p):
    r = 1 + 4 * p
    return fold(tf(lambda t: math.sin(math.pi * r * t)), 1 + 3 * p)


def cheb_saw(p):
    k = 1 + int(p * 7)
    return tf(lambda t: cheb(k, 0.9 * saw(t)) * 0.7 + 0.3 * saw(t))


def exp_fm(p):
    i = sweep(p, 0, 2.5)
    return tf(lambda t: math.sin(TAU * t * 2 ** 0 + i * (2 ** math.sin(TAU * 2 * t) - 1)))


def bit_fm(p):
    return crush(tf(lambda t: math.sin(TAU * t + 4 * p * math.sin(TAU * 5 * t))), sweep(p, 8, 2))


def formant_fm(p):
    c = 2 + int(p * 14)
    return tf(lambda t: math.sin(TAU * c * t + 1.5 * math.sin(TAU * t)) * (0.5 - 0.5 * math.cos(TAU * t)))


def vector_path(p):
    a = tf(lambda t: math.sin(TAU * t))
    shapes = [a, tf(tri), tf(saw), tf(lambda t: pulse(t, 0.5))]
    x, y = 0.5 + 0.5 * math.cos(TAU * p), 0.5 + 0.5 * math.sin(TAU * p)
    return [(1 - x) * (1 - y) * s0 + x * (1 - y) * s1 + (1 - x) * y * s2 + x * y * s3 for s0, s1, s2, s3 in zip(*shapes)]


def super_saw(p):
    offs = [0, 0.5, 0.25, 0.75, 0.125, 0.625, 0.375]
    return tf(lambda t: sum(saw(t + p * o) + 0.5 * saw(2 * t + p * o) for o in offs))


def ring_fm(p):
    return tf(lambda t: math.sin(TAU * t + 2 * p * math.sin(TAU * 4 * t)) * math.sin(TAU * 3 * t))


def fold_square(p):
    return fold(tf(lambda t: math.tanh(4 * math.sin(TAU * t))), sweep(p, 1, 8))


def drive_reso(p):
    return drive(saw_lp(sweep(p, 3, 30), 6), 3)


def pd_pulse_reso(p):
    r = 1 + 10 * p
    return tf(lambda t: (1 if t < 0.5 else -1) * math.sin(math.pi * 2 * t) ** 2 * math.cos(TAU * ((2 * r * t) % 1)))


def sine_crusher(p):
    return [math.sin(TAU * ((i - i % max(1, int(1 + 60 * p))) / N)) ** 3 for i in range(N)]


def pm_pulse(p):
    return tf(lambda t: pulse(t + 0.2 * p * math.sin(TAU * 3 * t), sweep(p, 0.5, 0.2)))


def harm_sync(p):
    r = 1 + 8 * p
    return tf(lambda t: math.sin(TAU * r * t) * (1 - t) + 0.4 * math.sin(TAU * t))


def wave_mult(p):
    return tf(lambda t: saw(t) * tri(t * (1 + int(p * 9))) + 0.2 * math.sin(TAU * t))


def asym_fold(p):
    return fold([v + 0.4 * p for v in tf(lambda t: math.sin(TAU * t))], sweep(p, 1, 5))


def crush_sync(p):
    r = 1 + 7 * p
    return crush(tf(lambda t: saw(r * t) * (1 - t) + 0.5 * math.sin(TAU * t)), sweep(p, 6, 3))


TABLES = {
    "Basic": {
        "ShapeCycle": shape_cycle, "SawToSquare": saw_to_square, "PulseSweep": pulse_sweep,
        "HardSync": hard_sync, "OctaveStack": octave_stack, "TanhDrive": tanh_drive,
        "SawBandwidth": saw_bandwidth, "SquareBandwidth": square_bandwidth, "TriBandwidth": tri_bandwidth,
        "HarmonicScan": harmonic_scan, "SineToSaw": sine_to_saw, "TriToSquare": tri_to_square,
        "RoundedSaw": rounded_saw, "SoftSquare": soft_square, "Trapezoid": trapezoid, "Rectify": rectify,
        "Staircase": staircase, "DoubleSaw": double_saw, "Drawbars": drawbars, "SyncSquare": sync_square,
        "SyncTriangle": sync_triangle, "Spike": spike, "PowerRamp": power_ramp, "SkewTriangle": skew_triangle,
        "PulsePair": pulse_pair,
    },
    "Synthesis": {
        "FMIndex": fm_index, "FMBell": fm_bell, "PhaseDistort": phase_distort, "Wavefolder": wavefolder,
        "Chebyshev": chebyshev, "Vowels": vowels, "FMRatio2": fm_ratio2, "FMRatioSweep": fm_ratio_sweep,
        "FMFeedback": fm_feedback, "FM3Op": fm_3op, "RingMod": ring_mod, "AMSidebands": am_sidebands,
        "CZSaw": cz_saw, "CZPulse": cz_pulse, "ResoSaw": reso_saw, "ResoSquare": reso_square,
        "FemaleVowels": female_vowels, "Choir": choir, "Phaser": phaser, "SyncFM": sync_fm,
        "AdditiveBell": additive_bell, "PolyShaper": poly_shaper, "SincPulse": sinc_pulse,
        "SpectralTilt": spectral_tilt, "SawStack": saw_stack,
    },
    "Misc": {
        "BitCrush": bit_crush, "PrimeSieve": prime_sieve, "CombNotch": comb_notch, "Weierstrass": weierstrass,
        "Logistic": logistic, "GaussTrain": gauss_train, "Epicycles": epicycles, "GlitchSteps": glitch_steps,
        "Mandelbrot": mandelbrot, "Lorenz": lorenz, "Rossler": rossler, "Collatz": collatz,
        "PiDigits": pi_digits, "ThueMorse": thue_morse, "Rule30": rule30, "Rule110": rule110,
        "PrimeGaps": prime_gaps, "ValueNoise": value_noise, "Bessel": bessel_tab, "Heartbeat": heartbeat,
        "Morse": morse, "NestedSaw": nested_saw, "Zeta": zeta, "Sierpinski": sierpinski, "FibWord": fib_word,
    },
    "Growl": {
        "GrowlFM": growl_fm, "GrowlFold": growl_fold, "Yoi": yoi, "YoiYoi": yoi_yoi, "WobbleLP": wobble_lp,
        "WobbleSquare": wobble_square, "Reese": reese, "Talker": talker, "Screech": screech,
        "NeuroFM": neuro_fm, "LaserSync": laser_sync, "DirtyCrush": dirty_crush, "Snarl": snarl,
        "Gnarl": gnarl, "Brostep": brostep, "Riddim": riddim, "MetalGrowl": metal_growl, "Squelch": squelch,
        "Ripper": ripper, "Tearout": tearout, "VowelGrowl": vowel_growl, "Hoover": hoover, "Wub": wub,
        "Zap": zap, "Mouth": mouth,
    },
    "Digital": {
        "BitXor": bit_xor, "BitAnd": bit_and, "ByteBeat": byte_beat, "Downsample": downsample,
        "AliasSaw": alias_saw, "WalshScan": walsh_scan, "WalshStack": walsh_stack, "PWMStack": pwm_stack,
        "Quantize": quantize, "GraySteps": gray_steps, "HardSwitch": hard_switch, "PulseTrain": pulse_train,
        "Polygon": polygon, "ModuloWrap": modulo_wrap, "BitFlip": bit_flip, "DigiFormant": digi_formant,
        "ChordSquare": chord_square, "ChordSaw": chord_saw, "Interleave": interleave,
        "PhaseScramble": phase_scramble, "MirrorSaw": mirror_saw, "Stutter": stutter, "Pixel": pixel,
        "Scramble": scramble, "SineCrusher": sine_crusher,
    },
    "Acoustic": {
        "Strings": strings, "Brass": brass, "Flute": flute, "Clarinet": clarinet, "Oboe": oboe,
        "Pluck": pluck, "PluckBright": pluck_bright, "Hammer": hammer, "OrganPipe": organ_pipe,
        "Marimba": marimba, "Vibes": vibes, "Glock": glock, "Kalimba": kalimba, "Tubular": tubular,
        "SteelDrum": steel_drum, "GlassBow": glass_bow, "Harpsichord": harpsichord, "GuitarBody": guitar_body,
        "BassPick": bass_pick, "BuzzBridge": buzz_bridge, "Reed": reed, "Sax": sax, "MutedHorn": muted_horn,
        "Whistle": whistle, "Cello": cello,
    },
    "Evolving": {
        "Shimmer": shimmer, "SpectralWalk": spectral_walk, "Drift": drift, "Breathing": breathing,
        "Unison": unison, "Galaxy": galaxy, "Aurora": aurora, "TwinPeaks": twin_peaks, "OddEven": odd_even,
        "Overtones": overtones, "SubSteps": sub_steps, "Blur": blur, "CombGlide": comb_glide,
        "GlassPad": glass_pad, "WarmPad": warm_pad, "PhaseSpin": phase_spin, "Dispersion": dispersion,
        "DreamVowels": dream_vowels, "Tidal": tidal, "Crystal": crystal, "Nebula": nebula,
        "Lullaby": lullaby, "FractalAdds": fractal_adds, "Spiral": spiral, "Fifths": fifths,
    },
    "Hybrid": {
        "FoldFM": fold_fm, "SyncPWM": sync_pwm, "RingSaw": ring_saw, "AMSquare": am_square,
        "PDTriWindow": pd_tri_window, "PDTrapWindow": pd_trap_window, "FMSquare": fm_square, "FMSaw": fm_saw,
        "TanhFM": tanh_fm, "FoldSync": fold_sync, "ChebSaw": cheb_saw, "ExpFM": exp_fm, "BitFM": bit_fm,
        "FormantFM": formant_fm, "VectorPath": vector_path, "SuperSaw": super_saw, "RingFM": ring_fm,
        "FoldSquare": fold_square, "DriveReso": drive_reso, "PDPulseReso": pd_pulse_reso, "PMPulse": pm_pulse,
        "HarmSync": harm_sync, "WaveMult": wave_mult, "AsymFold": asym_fold, "CrushSync": crush_sync,
    },
}
FLAT = {n: (c, f) for c, d in TABLES.items() for n, f in d.items()}


def finish(frame):
    dc = sum(frame) / N
    frame = [x - dc for x in frame]
    peak = max(abs(x) for x in frame) or 1.0
    return [0.95 * x / peak for x in frame]


def write_wav(path, samples):
    data = struct.pack("<%df" % len(samples), *samples)
    clm = b"<!>2048 10000000 wavetable moder"
    fmt = struct.pack("<HHIIHH", 3, 1, 48000, 48000 * 4, 4, 32)
    chunks = b"fmt " + struct.pack("<I", len(fmt)) + fmt
    chunks += b"clm " + struct.pack("<I", len(clm)) + clm
    chunks += b"data" + struct.pack("<I", len(data)) + data
    path.write_bytes(b"RIFF" + struct.pack("<I", 4 + len(chunks)) + b"WAVE" + chunks)


def build(args):
    name, out = args
    samples = []
    cat, fn = FLAT[name]
    for k in range(FRAMES):
        frame = fn(k / (FRAMES - 1))
        assert len(frame) == N and all(math.isfinite(x) for x in frame), name
        samples += finish(frame)
    d = Path(out) / cat
    d.mkdir(parents=True, exist_ok=True)
    write_wav(d / f"{name}.wav", samples)
    return f"{cat}/{name}"


def main(argv):
    out = Path(__file__).resolve().parent.parent / "presets" / "Wavetables" / "Moder"
    if "--out" in argv:
        i = argv.index("--out")
        out = Path(argv[i + 1])
        argv = argv[:i] + argv[i + 2:]
    names = argv or list(FLAT)
    for n in names:
        if n not in FLAT:
            sys.exit(f"unknown table {n}")
    out.mkdir(parents=True, exist_ok=True)
    with multiprocessing.Pool() as pool:
        for n in pool.imap_unordered(build, [(n, str(out)) for n in names]):
            print("wrote", n)


if __name__ == "__main__":
    main(sys.argv[1:])
