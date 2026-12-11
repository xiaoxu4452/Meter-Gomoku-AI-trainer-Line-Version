#!/usr/bin/env python3
"""Analyze framework-match.js output: score, Elo, CI, per-opening pairs, budget shape.

Usage: python tools/fw-analyze.py out.json [out2.json ...]

Why: a raw "21:16" says nothing about whether the gap is real, and a match that
spends 2.0 s on the opening and 0.4 s in the middle game is not the product's
behaviour. This prints the three things a strength claim needs: effect size with
an interval, opening-level pairing (each opening is played twice, colours
swapped, so a 2-0 sweep is much stronger evidence than two scattered wins), and
where the time actually went by ply.
"""
import json
import math
import statistics
import sys


def wilson(k, n, z=1.96):
    if n == 0:
        return 0.0, 0.0
    p = k / n
    d = 1 + z * z / n
    c = p + z * z / (2 * n)
    s = z * math.sqrt(p * (1 - p) / n + z * z / (4 * n * n))
    return (c - s) / d, (c + s) / d


def elo(score):
    if score <= 0:
        return -math.inf
    if score >= 1:
        return math.inf
    return -400 * math.log10(1 / score - 1)


def elo_err(lo, hi):
    # score interval -> Elo interval
    return elo(lo), elo(hi)


def phase_table(game, name):
    """ms/nodes by ply bucket for one side."""
    buckets = {}
    a_black = game["aIsBlack"]
    for t in game["trace"]:
        side_name = game["_a"] if (t["side"] == 1) == a_black else game["_b"]
        if side_name != name:
            continue
        ply = t.get("ply")
        if ply is None:
            continue
        b = min(ply // 8 * 8, 32)
        buckets.setdefault(b, []).append((t.get("ms", 0), t.get("nodes", 0), t.get("budget", 0)))
    return buckets


def main():
    for path in sys.argv[1:]:
        d = json.load(open(path, encoding="utf-8"))
        a, b = d["a"]["name"], d["b"]["name"]
        n = len(d["games"])
        wins = d["aWins"] + d["draws"] / 2
        score = wins / n
        lo, hi = wilson(wins, n)
        print(f"\n== {path}")
        print(f"   {a} vs {b}: {d['aWins']}W {d['bWins']}L {d['draws']}D  n={n}")
        print(f"   score {score:.3f}  CI95 [{lo:.3f}, {hi:.3f}]")
        print(f"   Elo {elo(score):+.1f}  CI95 [{elo(lo):+.1f}, {elo(hi):+.1f}]")
        print(f"   node ratio A/B {d['statA']['avgNodes'] / max(1, d['statB']['avgNodes']):.3f}"
              f"   ms A/B {d['statA']['avgMs']}/{d['statB']['avgMs']}"
              f"   nps A/B {d['statA']['nps']}/{d['statB']['nps']}")

        # opening pairing: key = opening tuple
        pairs = {}
        for g in d["games"]:
            key = tuple(map(tuple, g["opening"]))
            who = "A" if g["winName"] == a else ("B" if g["winName"] == b else "D")
            pairs.setdefault(key, []).append(who)
        sweep_a = sum(1 for v in pairs.values() if v.count("A") == 2)
        sweep_b = sum(1 for v in pairs.values() if v.count("B") == 2)
        split = sum(1 for v in pairs.values() if len(v) == 2 and v.count("A") == 1)
        print(f"   openings: {len(pairs)}  A-sweep {sweep_a}  B-sweep {sweep_b}  split {split}")

        # budget shape, when the profile used a pool
        for name in (a, b):
            rows = []
            for ply_b in range(0, 33, 8):
                ms = []
                for g in d["games"]:
                    a_black = g["aIsBlack"]
                    for i, t in enumerate(g["trace"]):
                        if t.get("ms") is None:
                            continue
                        ply = len(g["opening"]) + i
                        if min(ply // 8 * 8, 32) != ply_b:
                            continue
                        is_a = (t["side"] == 1) == a_black
                        if (is_a and name == a) or ((not is_a) and name == b):
                            ms.append(t["ms"])
                if ms:
                    rows.append(f"ply{ply_b:02d}+ {statistics.median(ms):.0f}ms(n={len(ms)})")
            print(f"   {name} median ms by ply: " + "  ".join(rows))


if __name__ == "__main__":
    main()
