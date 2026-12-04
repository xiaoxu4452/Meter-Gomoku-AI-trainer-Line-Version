#!/usr/bin/env python3
"""Compare per-root-move winrates of a candidate against the deep oracle.

Usage: python tools/acc-analyze.py oracle60.json cand.json [cand2.json ...]

Metrics follow draft/rapfi-accuracy-baseline: meanPp / maxPp (percentage points of
winrate deviation), Spearman rank correlation, top-1 and top-3 agreement, and the
fraction of oracle-decisive points the candidate also calls decisive in the same
direction. Points are matched by the move coordinate printed in INFO BESTLINE.
"""
import json
import os
import sys

# Positions that print only a couple of root moves (near-mate) can dominate meanPp on a
# small set; drop them when a floor is requested (ACC_MINPTS=8 for the 50-position set).
MINPTS = int(os.environ.get("ACC_MINPTS", "3"))
from itertools import combinations


def load(p):
    with open(p, encoding="utf-8") as f:
        return json.load(f)


def points(pos):
    """{first move 'x,y': winrate} — the first coordinate of BESTLINE is the root move."""
    out = {}
    for pt in pos.get("points", []):
        mv = pt.get("move")
        wr = pt.get("wr")
        if not mv or wr is None:
            continue
        key = mv.split()[0].rstrip(",")
        out[key] = float(wr)
    return out


def rank(v):
    order = sorted(range(len(v)), key=lambda i: v[i])
    r = [0.0] * len(v)
    k = 0
    while k < len(v):
        j = k
        while j + 1 < len(v) and v[order[j + 1]] == v[order[k]]:
            j += 1
        avg = (k + j + 2) / 2.0
        for t in range(k, j + 1):
            r[order[t]] = avg
        k = j + 1
    return r


def spearman(xs, ys):
    if len(xs) < 3:
        return None
    rx, ry = rank(xs), rank(ys)
    n = len(xs)
    d2 = sum((a - b) ** 2 for a, b in zip(rx, ry))
    return 1 - 6 * d2 / (n * (n * n - 1))


def main():
    oracle = load(sys.argv[1])
    cands = [load(p) for p in sys.argv[2:]]
    opos = {p["name"]: p for p in oracle["positions"]}

    header = f"{'candidate':16}{'pos':14}{'n':>4}{'meanPp':>9}{'maxPp':>8}{'spear':>8}{'top1':>7}{'top3':>7}{'dec':>7}"
    for c in cands:
        print(f"\n== {c['exe']}  @{c['ms']}ms  vs oracle @{oracle['ms']}ms")
        print(header)
        agg = {"n": 0, "sum": 0.0, "max": 0.0, "spear": [], "top1": [], "top3": [], "dec": []}
        for p in c["positions"]:
            name = p["name"]
            o = opos.get(name)
            if not o:
                continue
            op, cp = points(o), points(p)
            keys = [k for k in cp if k in op]
            if len(keys) < MINPTS:
                print(f"{'':16}{name:14}{len(keys):>4}   (mate / incomplete round, excluded)")
                continue
            xs = [op[k] for k in keys]
            ys = [cp[k] for k in keys]
            diffs = [abs(a - b) * 100 for a, b in zip(xs, ys)]
            mean_pp, max_pp = sum(diffs) / len(diffs), max(diffs)
            sp = spearman(xs, ys)
            ob = max(op, key=op.get)
            cb = max(cp, key=cp.get)
            o3 = set(sorted(op, key=op.get, reverse=True)[:3])
            c3 = set(sorted(cp, key=cp.get, reverse=True)[:3])
            dec_tot = [k for k in keys if abs(op[k] - 0.5) >= 0.30]
            dec_ok = [k for k in dec_tot if (op[k] - 0.5) * (cp[k] - 0.5) > 0]
            dec = len(dec_ok) / len(dec_tot) if dec_tot else None
            print(f"{'':16}{name:14}{len(keys):>4}{mean_pp:>9.2f}{max_pp:>8.2f}"
                  f"{(f'{sp:.3f}' if sp is not None else '   -'):>8}{str(ob == cb):>7}"
                  f"{len(o3 & c3) / 3:>7.2f}{(f'{dec:.2f}' if dec is not None else '   -'):>7}")
            agg["n"] += len(keys)
            agg["sum"] += sum(diffs)
            agg["max"] = max(agg["max"], max_pp)
            if sp is not None:
                agg["spear"].append(sp)
            agg["top1"].append(ob == cb)
            agg["top3"].append(len(o3 & c3) / 3)
            if dec is not None:
                agg["dec"].append(dec)
        if agg["n"]:
            print(f"{'':16}{'ALL':14}{agg['n']:>4}{agg['sum'] / agg['n']:>9.2f}{agg['max']:>8.2f}"
                  f"{(f'{sum(agg['spear']) / len(agg['spear']):.3f}' if agg['spear'] else '   -'):>8}"
                  f"{sum(agg['top1']) / len(agg['top1']):>7.2f}"
                  f"{sum(agg['top3']) / len(agg['top3']):>7.2f}"
                  f"{(f'{sum(agg['dec']) / len(agg['dec']):.2f}' if agg['dec'] else '   -'):>7}")


if __name__ == "__main__":
    main()
