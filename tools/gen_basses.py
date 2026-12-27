#!/usr/bin/env python3
"""Generate original bass multisamples in presets/Multisamples/Bass (stdlib only, deterministic).

Each bass: 9 zones rooted every 6 semitones (MIDI 24..72, covering keys 0..127), 48 kHz 24-bit mono
FLAC, plus <Name>.sfz. A zone is the attack (1.5 s, envelopes baked in) followed by a sustain loop.

Seamless loops for steady low tones: each zone's loop is a whole number of periods of its note
(about 2.5 s), and every other rate in a bass (detune in Hz, LFOs) is a multiple of 1 / loop length,
so the sustain is periodic over the loop; a short crossfade covers the sub-sample remainder.
Amp release belongs in the preset.

Basses:
  RubberMono   saw + sub square through a 4-pole ladder with a plucky filter envelope
  Reese        two saws beating against each other, sub sine, slow filter wobble, drive
  Deep808      sine with a pitch-drop attack and a click, saturated
  KnockFM      two-operator FM with a decaying index: woody knock into a round tone
  AcidSquelch  saw into a screaming resonant ladder, fast envelope, drive
  Upright      additive string: bright pluck decaying to a warm sustain, finger thump
  Growl        saw stack through formant filters morphing on a loop-locked LFO
  PWMFunk      pulse-width modulated pulse, snappy filter envelope
  FoldPunch    wavefolded triangle, fold depth decaying from snarl to body
  WarmTape     sine organ bass through tape saturation and gentle wow

Usage: python3 tools/gen_basses.py [--out DIR] [Name ...]   (default: all basses)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, dc_block, midi_hz, polyblep, seed_for, write_flac  # noqa: E402

ATTACK = 1.5          # seconds before the loop
LOOP_TARGET = 2.5     # loop length aimed for, rounded to whole periods
XFADE = 0.1
ROOTS = list(range(24, 73, 6))  # 9 zones


def zone_timing(f0):
    """Loop length in samples (whole periods of f0), loop start, total length."""
    cycles = max(1, round(LOOP_TARGET * f0))
    loop = round(cycles * SR / f0)
    start = int(ATTACK * SR)
    return loop, start, start + loop


def env(t, tau):
    return math.exp(-t / tau)


def ladder(src, cutoff_fn, res_fn, drive=1.5, every=8):
    """Four-pole transistor-ladder-style lowpass; cutoff_fn / res_fn take seconds."""
    tanh, exp = math.tanh, math.exp
    s1 = s2 = s3 = s4 = 0.0
    g = res = 0.0
    out = [0.0] * len(src)
    for i, v in enumerate(src):
        if i % every == 0:
            t = i / SR
            g = 1 - exp(-TAU * min(cutoff_fn(t), 0.4 * SR) / SR)
            res = res_fn(t)
        x = tanh(drive * v - res * s4)
        s1 += g * (x - tanh(s1))
        s2 += g * (tanh(s1) - tanh(s2))
        s3 += g * (tanh(s2) - tanh(s3))
        s4 += g * (tanh(s3) - tanh(s4))
        out[i] = s4
    return out


def saws(f0, offsets_hz, n, rng):
    """Band-limited saws at f0 + offset (Hz); offsets should be multiples of 1 / loop length."""
    ph = [rng.random() for _ in offsets_hz]
    out = [0.0] * n
    g = 1 / len(offsets_hz)
    for i in range(n):
        s = 0.0
        for k, off in enumerate(offsets_hz):
            dt = (f0 + off) / SR
            p = ph[k] + dt
            if p >= 1.0:
                p -= 1.0
            ph[k] = p
            s += (2 * p - 1) - polyblep(p, dt)
        out[i] = s * g
    return out


# ================================================================== basses
# Each takes (root, loop_samples, total_samples) and returns total_samples floats.

def b_rubbermono(root, L, n):
    rng = random.Random(seed_for("RubberMono", root))
    f0 = midi_hz(root)
    sq_ph = rng.random()
    src = saws(f0, (0.0,), n, rng)
    for i in range(n):
        dt = f0 * 0.5 / SR
        sq_ph = (sq_ph + dt) % 1.0
        p2 = (sq_ph + 0.5) % 1.0
        sq = ((2 * sq_ph - 1) - polyblep(sq_ph, dt)) - ((2 * p2 - 1) - polyblep(p2, dt))
        src[i] = 0.7 * src[i] + 0.35 * sq * 0.5
    lo = max(f0 * 2.5, 90.0)
    return ladder(src, lambda t: lo + min(f0 * 22, 6000) * env(t, 0.12), lambda t: 1.6, drive=1.8)


def b_reese(root, L, n):
    rng = random.Random(seed_for("Reese", root))
    f0 = midi_hz(root)
    beat = 2 * SR / L                         # ~0.8 Hz either side: beats locked to the loop
    src = saws(f0, (-beat, beat, 0.0), n, rng)
    sin, tanh = math.sin, math.tanh
    Ls = L / SR
    for i in range(n):
        src[i] = tanh(1.6 * src[i]) * 0.8 + 0.45 * sin(TAU * f0 * i / SR)
    return ladder(src, lambda t: min(f0 * (4 + 3 * (0.5 + 0.5 * sin(TAU * t / Ls))), 3000), lambda t: 1.0, drive=1.4)


def b_deep808(root, L, n):
    rng = random.Random(seed_for("Deep808", root))
    f0 = midi_hz(root)
    sin, tanh = math.sin, math.tanh
    ph = 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        f = f0 * 2 ** (1.0 * env(t, 0.035))          # drops an octave into the note
        ph += TAU * f / SR
        click = rng.uniform(-1, 1) * env(t, 0.004) * 0.6
        out[i] = tanh(2.2 * sin(ph)) * 0.8 + click
    return out


def b_knockfm(root, L, n):
    rng = random.Random(seed_for("KnockFM", root))
    f0 = midi_hz(root)
    sin = math.sin
    pc, pm, pm2 = rng.random() * TAU, rng.random() * TAU, rng.random() * TAU
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        idx = 0.9 + 4.5 * env(t, 0.09)
        idx2 = 2.5 * env(t, 0.02)                    # the knock: a short 7x partial burst
        pc += TAU * f0 / SR
        pm += TAU * f0 / SR
        pm2 += TAU * f0 * 7 / SR
        out[i] = sin(pc + idx * sin(pm) + idx2 * sin(pm2))
    return out


def b_acidsquelch(root, L, n):
    rng = random.Random(seed_for("AcidSquelch", root))
    f0 = midi_hz(root)
    src = saws(f0, (0.0,), n, rng)
    lo = max(f0 * 2.0, 80.0)
    out = ladder(src, lambda t: lo + min(f0 * 30, 7000) * env(t, 0.18) + f0 * 2.5,
                 lambda t: 3.55, drive=2.4, every=4)
    return [math.tanh(1.8 * v) for v in out]


def b_upright(root, L, n):
    rng = random.Random(seed_for("Upright", root))
    f0 = midi_hz(root)
    sin = math.sin
    parts = []
    for k in range(1, 25):
        f = f0 * k
        if f > 0.42 * SR:
            break
        peak = 1 / k ** 0.9
        sus = 1 / k ** 2.2 * (1.0 if k < 6 else 0.4)
        parts.append((TAU * f / SR, rng.random() * TAU, peak, sus, 0.25 / (1 + 0.35 * k)))
    lp = 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        s = 0.0
        for inc, p0, peak, sus, tau in parts:
            s += (sus + (peak - sus) * env(t, tau)) * sin(inc * i + p0)
        nz = rng.uniform(-1, 1)
        lp += 0.02 * (nz - lp)
        out[i] = s + lp * env(t, 0.03) * 6.0          # finger thump
    return out


def b_growl(root, L, n):
    rng = random.Random(seed_for("Growl", root))
    f0 = midi_hz(root)
    sin = math.sin
    Ls = L / SR
    d = 1 / Ls
    src = saws(f0, (-d, 0.0, d), n, rng)
    vowels = [(700, 1100), (400, 800), (300, 2200), (600, 1700)]
    lp, bp = [0.0, 0.0], [0.0, 0.0]
    out = [0.0] * n
    fc, qd = [0.0, 0.0], [0.0, 0.0]
    for i in range(n):
        t = i / SR
        if i % 16 == 0:
            pos = (t / Ls * 4) % 4                     # four vowels per loop
            a = int(pos)
            fr = pos - a
            fr = fr * fr * (3 - 2 * fr)
            for k in range(2):
                F = vowels[a][k] + (vowels[(a + 1) % 4][k] - vowels[a][k]) * fr
                fc[k] = 2 * sin(math.pi * F / SR)
                qd[k] = 0.25
        x = math.tanh(2.0 * src[i])
        y = 0.0
        for k in range(2):
            hp = x - lp[k] - qd[k] * bp[k]
            bp[k] += fc[k] * hp
            lp[k] += fc[k] * bp[k]
            y += bp[k] * (1.0 if k == 0 else 0.6)
        out[i] = y * 0.5 + 0.4 * sin(TAU * f0 * i / SR)   # sub keeps the root
    return out


def b_pwmfunk(root, L, n):
    rng = random.Random(seed_for("PWMFunk", root))
    f0 = midi_hz(root)
    sin = math.sin
    Ls = L / SR
    ph = rng.random()
    src = [0.0] * n
    for i in range(n):
        t = i / SR
        width = 0.5 + 0.38 * sin(TAU * 2 * t / Ls)
        dt = f0 / SR
        ph = (ph + dt) % 1.0
        p2 = (ph + width) % 1.0
        src[i] = (((2 * ph - 1) - polyblep(ph, dt)) - ((2 * p2 - 1) - polyblep(p2, dt))) * 0.5
    lo = max(f0 * 3, 110.0)
    return ladder(src, lambda t: lo + min(f0 * 16, 5000) * env(t, 0.07), lambda t: 2.2, drive=1.6)


def b_foldpunch(root, L, n):
    rng = random.Random(seed_for("FoldPunch", root))
    f0 = midi_hz(root)
    sin = math.sin
    p0 = rng.random()
    gmax = max(1.5, min(6.0, 3000.0 / f0))
    lp = 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        ph = (p0 + f0 * i / SR) % 1.0
        tri = 4 * abs(ph - 0.5) - 1
        depth = 1.3 + (gmax - 1.3) * env(t, 0.15)
        s = sin(depth * tri * 1.6)
        lp += 0.35 * (s - lp)
        out[i] = 0.7 * lp + 0.4 * sin(TAU * f0 * i / SR)
    return out


def b_warmtape(root, L, n):
    rng = random.Random(seed_for("WarmTape", root))
    f0 = midi_hz(root)
    sin, tanh = math.sin, math.tanh
    Ls = L / SR
    p0 = rng.random() * TAU
    lp = 0.0
    out = [0.0] * n
    for i in range(n):
        t = i / SR
        # wow as phase modulation at loop-locked rates keeps the sustain periodic
        ph = TAU * f0 * t + p0 + 0.05 * sin(TAU * 2 * t / Ls) + 0.02 * sin(TAU * 9 * t / Ls)
        s = sin(ph) + 0.45 * sin(2 * ph) + 0.2 * sin(3 * ph) + 0.08 * sin(4 * ph)
        s = tanh(1.7 * s * 0.6) * (1 + 0.3 * env(t, 0.05))
        lp += 0.3 * (s - lp)
        out[i] = lp
    return out


BASSES = {
    "RubberMono": (b_rubbermono, "saw + sub square through a 4-pole ladder with a plucky filter envelope"),
    "Reese": (b_reese, "two saws beating, sub sine, slow filter wobble, drive"),
    "Deep808": (b_deep808, "sine with a pitch-drop attack and a click, saturated"),
    "KnockFM": (b_knockfm, "two-operator FM with a decaying index: woody knock into a round tone"),
    "AcidSquelch": (b_acidsquelch, "saw into a screaming resonant ladder, fast envelope, drive"),
    "Upright": (b_upright, "additive string: bright pluck decaying to a warm sustain, finger thump"),
    "Growl": (b_growl, "saw stack through formant filters morphing on a loop-locked LFO"),
    "PWMFunk": (b_pwmfunk, "pulse-width modulated pulse with a snappy filter envelope"),
    "FoldPunch": (b_foldpunch, "wavefolded triangle, fold depth decaying from snarl to body"),
    "WarmTape": (b_warmtape, "sine organ bass through tape saturation and gentle wow"),
}


# ================================================================== output

def finish(x, start, target_rms=0.25, max_peak=0.9):
    x = dc_block(x, cutoff=8.0)
    rms = math.sqrt(sum(v * v for v in x[start:]) / (len(x) - start)) or 1.0
    peak = max(abs(v) for v in x) or 1.0
    g = min(target_rms / rms, max_peak / peak)
    fi = int(0.001 * SR)
    return [v * g * min(i / fi, 1.0) for i, v in enumerate(x)]


def bake_loop(x, start, loop):
    """Short linear crossfade into the loop end. The sustain is already periodic over `loop`, so both
    sides are (nearly) the same signal: equal-power gains would bump the level by up to 3 dB."""
    le, X = start + loop, int(XFADE * SR)
    src = x[:]
    for i in range(le - X, le):
        t = (i - (le - X)) / X
        x[i] = src[i] * (1 - t) + src[i - loop] * t
    return x


def render_zone(job):
    name, idx, root, out_dir = job
    loop, start, total = zone_timing(midi_hz(root))
    x = BASSES[name][0](root, loop, total)
    x = bake_loop(finish(x, start), start, loop)
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, total, start, start + loop - 1


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Bass"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(BASSES)
    for nme in names:
        if nme not in BASSES:
            raise SystemExit(f"unknown bass '{nme}' (have: {', '.join(BASSES)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(ROOTS, start=1)]
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs)

    for nme in names:
        lines = [
            f"// {nme}: {BASSES[nme][1]}. Generated by tools/gen_basses.py.",
            "// Attack baked in; suggested amp envelope in the preset: attack 0, sustain full, release ~0.25 s.",
            "",
            "<group>",
        ]
        for name, idx, root, fname, total, ls, le in results:
            if name != nme:
                continue
            lo = 0 if idx == 1 else root - 3
            hi = 127 if idx == len(ROOTS) else root + 2
            lines.append(
                f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} "
                f"offset=0 end={total - 1} loop_mode=loop_continuous loop_start={ls} loop_end={le}"
            )
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
