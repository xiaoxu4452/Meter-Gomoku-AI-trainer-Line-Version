#!/usr/bin/env python3
"""q13-analyze.py -- summarise a fixed-depth ordering sweep.

Move ordering only changes *how fast* a depth is reached, not what depth 13 means, so the
metric is the node count needed to finish the same depth: fewer nodes at equal depth and
equal quality is a pure gain. Anything that changes the root move also needs a match before
it can be believed, which is why the top-1 agreement column is printed next to the nodes.

usage: python tools/q13-analyze.py _engine_bench/q13-*.json
"""
import json
import sys
import os
import statistics


def load(path):
    d = json.load(open(path, encoding="utf-8"))
    rows = []
    for p in d["positions"]:
        pts = p.get("points", [])
        best = pts[0]["move"] if pts else None
        rows.append(
            {
                "name": p["name"],
                "depth": p.get("depth", 0),
                "nodes": p.get("nodes", 0),
                "best": best,
            }
        )
    return rows


def main(paths):
    ctrl_path = next((p for p in paths if "ctrl" in os.path.basename(p)), None)
    if ctrl_path is None:
        sys.exit("need a *ctrl*.json in the list")
    ctrl = {r["name"]: r for r in load(ctrl_path)}
    ctrl_nodes = sum(r["nodes"] for r in ctrl.values() if r["depth"] >= 13)

    print(f"{'variant':10}{'done':>6}{'nodes(M)':>10}{'vs ctrl':>9}{'top1==ctrl':>12}")
    print(f"{'ctrl':10}{sum(1 for r in ctrl.values() if r['depth'] >= 13):6d}"
          f"{ctrl_nodes / 1e6:10.3f}{0.0:9.1f}{'-':>12}")

    for path in sorted(paths):
        tag = os.path.basename(path)[4:-5]
        if tag == "ctrl":
            continue
        rows = load(path)
        common = [r for r in rows if r["name"] in ctrl and r["depth"] >= 13
                  and ctrl[r["name"]]["depth"] >= 13]
        nodes = sum(r["nodes"] for r in common)
        base = sum(ctrl[r["name"]]["nodes"] for r in common)
        same = sum(1 for r in common if r["best"] == ctrl[r["name"]]["best"])
        print(f"{tag:10}{len(common):6d}{nodes / 1e6:10.3f}"
              f"{(nodes / base - 1) * 100:+9.1f}{f'{same}/{len(common)}':>12}")


if __name__ == "__main__":
    main(sys.argv[1:])
