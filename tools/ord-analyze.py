#!/usr/bin/env python3
"""ord-analyze.py -- compare fixed-depth searches by node count, with a real CI.

Why this exists: the ordering sweep that produced the "hattack 80 saves 5.1% nodes"
claim picked the best of a dozen variants on 16 positions. The per-position spread of
node counts at a fixed depth is about 12%, so the standard error of a 16-position mean
is ~3%: picking the minimum of 12 such means is guaranteed to look 2-4% better than the
truth. This script reports the paired difference with a bootstrap CI and the win/loss
split, which is what a selection needs to be judged on.

usage:
  python tools/ord-analyze.py control.json variant.json [variant2.json ...]
"""

import json
import random
import statistics
import sys


def load(path):
    d = json.load(open(path, encoding='utf-8'))
    out = {}
    for p in d['positions']:
        out[p['name']] = p
    return d, out


def paired(base, var):
    """Per-position node ratio var/base, and the win/loss count."""
    common = [k for k in base if k in var]
    ratios = []
    for k in common:
        b = base[k]['nodes']
        v = var[k]['nodes']
        if b <= 0:
            continue
        ratios.append(v / b)
    return common, ratios


def boot_ci(ratios, reps=8000, seed=12345):
    rnd = random.Random(seed)
    means = []
    n = len(ratios)
    for _ in range(reps):
        s = 0.0
        for _ in range(n):
            s += ratios[rnd.randrange(n)]
        means.append(s / n)
    means.sort()
    lo = means[int(0.025 * reps)]
    hi = means[int(0.975 * reps)]
    return lo, hi


def main(argv):
    if len(argv) < 3:
        print(__doc__)
        return 2
    meta, base = load(argv[1])
    names = list(base)
    nodes_base = sum(base[k]['nodes'] for k in names)
    depths_base = statistics.median(base[k]['depth'] for k in names)
    print(f'control: {len(names)} positions, {nodes_base / 1e6:.1f}M nodes, '
          f'median depth {depths_base:g}')
    print()
    print(f"{'variant':26}{'pos':>5}{'nodes M':>10}{'vs ctrl':>9}{'CI95':>18}"
          f"{'better':>8}{'worse':>7}")
    for path in argv[2:]:
        _, var = load(path)
        common, ratios = paired(base, var)
        if not ratios:
            print(f'{path:26} -- no overlapping positions')
            continue
        mean = sum(ratios) / len(ratios)
        lo, hi = boot_ci(ratios)
        worse = sum(1 for r in ratios if r > 1.0)
        better = sum(1 for r in ratios if r < 1.0)
        total = sum(var[k]['nodes'] for k in common)
        tag = path.split('/')[-1].replace('.json', '')
        print(f'{tag:26}{len(ratios):5d}{total / 1e6:10.1f}'
              f'{100 * (mean - 1):+8.1f}%'
              f'   [{100 * (lo - 1):+5.1f},{100 * (hi - 1):+5.1f}]'
              f'{better:8d}{worse:7d}')
    print()
    print('Read it as: the CI is what decides. A variant whose CI crosses 0 is unproven, '
          'however good its point estimate looks.')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv))
