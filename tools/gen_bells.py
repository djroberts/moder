#!/usr/bin/env python3
"""Generate realistic struck-bell multisamples in presets/Multisamples/Bells (stdlib only, deterministic).

Modal synthesis, not oscillators: each bell is a set of resonant modes at that instrument's own
(inharmonic) frequency ratios. What makes them sound real rather than synthetic:
  - every mode is a doublet: two slightly split frequencies (bells are never perfectly symmetric),
    with uneven levels, so partials beat and shimmer as they decay;
  - each mode decays at its own rate, higher modes faster (T60 ~ (f_pitch / f) ** p);
  - the mallet: hardness filters which modes get excited, a contact time softens the onset,
    and a short contact-noise burst sits on the attack;
  - small per-zone variation of ratios and levels (no two bells identical);
  - a small room (four-line feedback delay network) at low mix.
Pitch is mapped to the partial a listener hears as the strike note (e.g. a church bell's nominal).

Each bell: 11 zones rooted every 6 semitones (MIDI 36..96, covering keys 0..127), one-shots
(loop_mode=one_shot: they ring out whatever the key does), 48 kHz 24-bit mono FLAC.

Usage: python3 tools/gen_bells.py [--out DIR] [Name ...]   (default: all bells)
"""
import math
import multiprocessing
import random
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from gen_pads import SR, TAU, dc_block, fdn, midi_hz, seed_for, write_flac  # noqa: E402

ROOTS = list(range(36, 97, 6))  # 11 zones

# modes: (ratio, level). pitch: the ratio heard as the note. t60: seconds at the pitch partial (at C4,
# shorter for higher zones). p: how much faster higher modes die. hard: mallet hardness (excites up to
# about hard * f0). contact: contact time (ms). noise: strike-noise level. split: doublet spread.
BELLS = {
    "ChurchBell": dict(
        desc="tuned tower bell: hum, prime, minor-third tierce, quint, nominal; long beating decay",
        modes=[(0.5, 0.55), (1.0, 0.6), (1.2, 0.75), (1.5, 0.3), (2.0, 1.0), (2.51, 0.4), (2.66, 0.35),
               (3.01, 0.3), (4.17, 0.25), (5.43, 0.18), (6.8, 0.12), (8.3, 0.07)],
        pitch=2.0, t60=9.0, p=1.0, hard=9.0, contact=0.8, noise=0.05, split=0.0012, length=13.0, room=0.14),
    "Handbell": dict(
        desc="bronze handbell: fundamental and tuned twelfth, clean sweet ring",
        modes=[(1.0, 1.0), (2.42, 0.22), (3.0, 0.6), (4.15, 0.18), (5.3, 0.14), (6.4, 0.09), (7.6, 0.05)],
        pitch=1.0, t60=5.5, p=1.1, hard=7.0, contact=1.0, noise=0.03, split=0.0008, length=7.0, room=0.12),
    "TubularBell": dict(
        desc="orchestral chime: free-bar modes whose 4th-6th form the 2:3:4 heard as the note",
        modes=[(9, 0.25), (25, 0.55), (49, 0.85), (81, 1.0), (121, 0.9), (169, 0.7), (225, 0.5), (289, 0.35), (361, 0.22)],
        pitch=40.5, t60=8.0, p=0.7, hard=14.0, contact=0.4, noise=0.06, split=0.0006, length=9.0, room=0.14),
    "Glockenspiel": dict(
        desc="steel bars, hard mallet: bright, short, crystalline",
        modes=[(1.0, 1.0), (2.76, 0.45), (5.40, 0.25), (8.93, 0.12)],
        pitch=1.0, t60=3.0, p=1.0, hard=12.0, contact=0.3, noise=0.05, split=0.0004, length=4.5, room=0.12),
    "Crotales": dict(
        desc="antique cymbals: tuned bronze discs, long sparkling ring",
        modes=[(1.0, 1.0), (2.30, 0.6), (3.99, 0.45), (6.13, 0.3), (8.6, 0.2), (11.4, 0.12)],
        pitch=1.0, t60=7.0, p=0.6, hard=14.0, contact=0.25, noise=0.07, split=0.0010, length=8.0, room=0.12),
    "SingingBowl": dict(
        desc="struck Himalayan bowl: wide doublets that wobble, very long decay, soft mallet",
        modes=[(1.0, 1.0), (2.71, 0.55), (5.13, 0.3), (8.27, 0.15), (12.1, 0.07)],
        pitch=1.0, t60=14.0, p=0.8, hard=4.0, contact=2.0, noise=0.015, split=0.0030, length=14.0, room=0.12),
    "Bonang": dict(
        desc="gamelan kettle gong: padded mallet, warm inharmonic bronze",
        modes=[(1.0, 1.0), (2.03, 0.35), (2.76, 0.3), (3.53, 0.2), (4.9, 0.12), (6.1, 0.07)],
        pitch=1.0, t60=4.0, p=0.9, hard=5.0, contact=1.5, noise=0.03, split=0.0015, length=6.0, room=0.13),
    "Celesta": dict(
        desc="felt hammer on steel plates over wooden resonators: soft, pure, short",
        modes=[(1.0, 1.0), (2.76, 0.08), (5.40, 0.04), (8.93, 0.02)],
        pitch=1.0, t60=2.5, p=1.2, hard=3.0, contact=2.5, noise=0.02, split=0.0003, length=4.0, room=0.14),
    "MusicBox": dict(
        desc="plucked steel comb tine: cantilever modes, tiny pluck click",
        modes=[(1.0, 1.0), (2.0, 0.05), (6.27, 0.35), (17.55, 0.12)],
        pitch=1.0, t60=3.0, p=0.9, hard=20.0, contact=0.15, noise=0.04, split=0.0004, length=4.5, room=0.10),
    "TempleBell": dict(
        desc="great temple bell struck with a log: deep, slow beating, very long",
        modes=[(1.0, 1.0), (1.68, 0.5), (2.43, 0.6), (2.98, 0.4), (3.9, 0.35), (4.95, 0.2), (6.1, 0.12)],
        pitch=1.0, t60=18.0, p=0.8, hard=2.5, contact=4.0, noise=0.02, split=0.0040, length=16.0, room=0.16),
}


def render(name, root):
    b = BELLS[name]
    rng = random.Random(seed_for(name, root))
    f0 = midi_hz(root)
    unit = f0 / b["pitch"]
    n = int(b["length"] * SR)
    t60_pitch = b["t60"] * (261.63 / f0) ** 0.35           # small bells ring shorter
    fc = b["hard"] * f0
    out = [0.0] * n

    for ratio, level in b["modes"]:
        f = unit * ratio * (1 + rng.uniform(-0.003, 0.003))   # no two bells alike
        if f > 0.45 * SR or f < 20:
            continue
        excite = level * rng.uniform(0.8, 1.2) / math.sqrt(1 + (f / fc) ** 2)
        t60 = max(0.12, t60_pitch * (f0 / f) ** b["p"])
        tau = t60 / 6.91
        r = math.exp(-1 / (tau * SR))
        split = b["split"] * rng.uniform(0.5, 1.5)
        share = rng.uniform(0.55, 0.8)
        for df, a in ((-split, share), (split, 1 - share)):
            w = TAU * f * (1 + df) / SR
            # damped resonator by recursion: y[k] = 2 r cos(w) y[k-1] - r^2 y[k-2], starting at phase 0
            c1, c2 = 2 * r * math.cos(w), r * r
            amp = excite * a
            y2, y1 = 0.0, amp * r * math.sin(w)
            out[1] += y1
            for k in range(2, n):
                y = c1 * y1 - c2 * y2
                y2, y1 = y1, y
                out[k] += y
                if k & 1023 == 0 and abs(y1) < 1e-7 and abs(y2) < 1e-7:
                    break

    # Mallet contact: soften the onset, add a short band-limited contact noise.
    tc = b["contact"] / 1000
    lp = hp_prev = hp = 0.0
    nl = b["noise"] * sum(lv for _, lv in b["modes"]) * 0.5
    a_lp = 1 - math.exp(-TAU * min(fc, 0.4 * SR) / SR)
    for k in range(min(n, int(0.08 * SR))):
        t = k / SR
        out[k] *= 1 - math.exp(-t / max(tc * 0.35, 1e-5))
        nz = rng.uniform(-1, 1)
        lp += a_lp * (nz - lp)
        hp = 0.97 * (hp + lp - hp_prev)
        hp_prev = lp
        out[k] += hp * nl * math.exp(-t / (tc + 0.002))

    out = fdn(out, mix=b["room"], size=0.7, fb=0.78, damp=0.45)
    out = dc_block(out, cutoff=10.0)
    peak = max(abs(v) for v in out) or 1.0
    fade = int(0.2 * b["length"] * SR)          # long, gentle: a still-ringing low bell fades rather than stops
    for k in range(n - fade, n):
        x = (n - k) / fade
        out[k] *= x * x
    return [v * 0.9 / peak for v in out]


def render_zone(job):
    name, idx, root, out_dir = job
    x = render(name, root)
    fname = f"{name}_S{idx}.flac"
    write_flac(Path(out_dir) / fname, x)
    return name, idx, root, fname, len(x)


def main():
    args = sys.argv[1:]
    out_dir = Path(__file__).resolve().parent.parent / "presets/Multisamples/Bells"
    if "--out" in args:
        k = args.index("--out")
        out_dir = Path(args[k + 1])
        del args[k:k + 2]
    names = args or list(BELLS)
    for nme in names:
        if nme not in BELLS:
            raise SystemExit(f"unknown bell '{nme}' (have: {', '.join(BELLS)})")
    out_dir.mkdir(parents=True, exist_ok=True)

    jobs = [(nme, i, r, str(out_dir)) for nme in names for i, r in enumerate(ROOTS, start=1)]
    with multiprocessing.Pool() as pool:
        results = pool.map(render_zone, jobs)

    for nme in names:
        lines = [
            f"// {nme}: {BELLS[nme]['desc']}. Generated by tools/gen_bells.py (modal synthesis).",
            "// One-shots: they ring out fully. Suggested amp envelope: attack 0, sustain full, long release.",
            "",
            "<group>",
        ]
        for name, idx, root, fname, length in results:
            if name != nme:
                continue
            lo = 0 if idx == 1 else root - 3
            hi = 127 if idx == len(ROOTS) else root + 2
            lines.append(f"<region> sample={fname} pitch_keycenter={root} lokey={lo} hikey={hi} "
                         f"offset=0 end={length - 1} loop_mode=one_shot")
        (out_dir / f"{nme}.sfz").write_text("\n".join(lines) + "\n")
        print(f"wrote {nme}.sfz")


if __name__ == "__main__":
    main()
