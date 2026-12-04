#!/usr/bin/env python3
"""Paired comparison of two candidates against one deep oracle.

Why: meanPp pooled over root-move points hides the fact that points inside one
position are correlated. The honest error bar resamples POSITIONS, not points.
This prints the per-position meanPp of both candidates and a bootstrap CI for
the paired difference (A - B), negative meaning A is closer to the oracle.

Usage: python tools/acc-paired.py oracle.json A.json B.json [--minpts 8] [--boot 5000]
"""
import json
import random
import sys


def points(pos):
    out = {}
    for pt in pos.get("points", []):
        mv, wr = pt.get("move"), pt.get("wr")
        if not mv or wr is None:
            continue
        out[mv.split()[0].rstrip(",")] = float(wr)
    return out


def per_position(oracle, cand, minpts):
    opos = {p["name"]: p for p in oracle["positions"]}
    rows = []
    for p in cand["positions"]:
        o = opos.get(p["name"])
        if not o:
            continue
        op, cp = points(o), points(p)
        keys = [k for k in cp if k in op]
        if len(keys) < minpts:
            continue
        d = [abs(op[k] - cp[k]) * 100 for k in keys]
        rows.append((p["name"], sum(d) / len(d), len(keys)))
    return rows


def main():
    argv = sys.argv[1:]
    minpts = 8
    boot = 5000
    if "--minpts" in argv:
        minpts = int(argv[argv.index("--minpts") + 1])
    if "--boot" in argv:
        boot = int(argv[argv.index("--boot") + 1])
    paths = [a for a in argv if not a.startswith("--")][:3]
    oracle = json.load(open(paths[0], encoding="utf-8"))
    a = json.load(open(paths[1], encoding="utf-8"))
    b = json.load(open(paths[2], encoding="utf-8"))

    ra = per_position(oracle, a, minpts)
    rb = per_position(oracle, b, minpts)
    db = {n: v for n, v, _ in rb}
    pairs = [(n, v, db[n]) for n, v, _ in ra if n in db]
    n = len(pairs)

    ma = sum(v for _, v, _ in pairs) / n
    mb = sum(w for _, _, w in pairs) / n
    diff = [v - w for _, v, w in pairs]
    md = sum(diff) / n

    random.seed(7)
    means = []
    for _ in range(boot):
        s = 0.0
        for _ in range(n):
            s += diff[random.randrange(n)]
        means.append(s / n)
    means.sort()
    lo, hi = means[int(0.025 * boot)], means[int(0.975 * boot)]
    p_better = sum(1 for m in means if m < 0) / boot

    print(f"positions compared: {n}  (min points/position {minpts})")
    print(f"A = {a['exe'].split(chr(92))[-1]}  meanPp {ma:.2f}")
    print(f"B = {b['exe'].split(chr(92))[-1]}  meanPp {mb:.2f}")
    print(f"paired difference A-B: {md:+.2f} pp   95% CI [{lo:+.2f}, {hi:+.2f}]   P(A better) {p_better:.3f}")
    wins = sum(1 for d in diff if d < 0)
    ties = sum(1 for d in diff if d == 0)
    print(f"per-position: A better {wins}, B better {n - wins - ties}, tie {ties}")
    print()
    print(f"{'position':16}{'A':>8}{'B':>8}{'A-B':>8}")
    for (name, v, w) in sorted(pairs, key=lambda t: t[1] - t[2]):
        print(f"{name:16}{v:8.2f}{w:8.2f}{v - w:+8.2f}")


if __name__ == "__main__":
    main()
