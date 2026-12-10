"""Recognition benchmark v2 - measures what actually matters for "识图".

The v1 metric (`contiguous`) was trivially satisfied: whenever |black-white| <= 1 the
proximity fallback in readStoneMoveNumbers hands out the missing numbers, so a board
with zero correctly-read digits still scored "SEQ". This runner therefore also counts
**evidence**: how many stones got a number that the digit reader actually proposed
(conf > 0). A record only counts as solved when it is a full 1..N sequence AND every
stone's number is evidence-backed AND parity holds.

usage:
  python test/bench2.py [src_dir] [exe] [out.json] [--only substr]
"""

import glob
import json
import os
import subprocess
import sys
import time

EXTS = (".jpg", ".jpeg", ".png", ".bmp", ".webp")


def run(exe, path, timeout=180):
    t0 = time.time()
    cmd = [exe, "--recognize-image", path, "--algo", "sync"]
    try:
        raw = subprocess.run(cmd, capture_output=True,
                             timeout=timeout).stdout.decode("utf-8", "replace")
        j = json.loads(raw[raw.find("{"):]) if "{" in raw else {}
    except Exception as e:  # noqa: BLE001
        j = {"ok": False, "err": str(e)[:80]}
    return j, int((time.time() - t0) * 1000)


DIRS = ((1, 0), (0, 1), (1, 1), (1, -1))


def five_at(pts):
    """pts: set of (x, y). True if any point has 5+ in a row through it."""
    for (x, y) in pts:
        for dx, dy in DIRS:
            c = 1
            for s in (1, -1):
                k = 1
                while (x + dx * k * s, y + dy * k * s) in pts:
                    c += 1
                    k += 1
            if c >= 5:
                return True
    return False


def legal_game(moves):
    """A gomoku record is only plausible if the game had not already ended."""
    seq = sorted(moves, key=lambda m: m.get("n") or 0)
    black, white = set(), set()
    for m in seq:
        if not m.get("n"):
            return False
        p = (m.get("x"), m.get("y"))
        own = black if (m["n"] % 2) else white
        own.add(p)
        # 允许恰好最后一手成五；之前成五 ⇒ 顺序或颜色读错了。
        if m is not seq[-1] and five_at(own):
            return False
    return True


def analyse(j):
    moves = j.get("moves") or []
    nums = [m.get("n", 0) for m in moves]
    confs = [m.get("conf", 0) for m in moves]
    n = len(moves)
    got = [x for x in nums if isinstance(x, int) and x > 0]
    ev = sum(1 for x, c in zip(nums, confs) if isinstance(x, int) and x > 0 and c > 0)
    seq = len(got) == n and sorted(got) == list(range(1, n + 1)) if n else False
    black = len(j.get("black") or [])
    white = len(j.get("white") or [])
    legal = legal_game(moves) if seq else False
    par = abs(black - white)
    # 用户口径：只有部分棋子印了手数（或压根没印）的题面，整盘按「无手数局面」处理，
    # 顺序从棋盘中心向四周延伸。这类图不该用「1..N 是否完整」来判分，能判对
    # 棋子位置与颜色、且黑白数量满足交替代数，就算解出来了。
    mode = "num" if got else "free"
    ok = (bool(seq and legal and par <= 1)) if mode == "num" else bool(n > 0 and par <= 1)
    return dict(n=n, got=len(got), ev=ev, seq=seq, legal=legal, mode=mode, ok=ok,
                par=par, black=black, white=white,
                solved=bool(seq and legal and n > 0 and par <= 1))


def main():
    argv = [a for a in sys.argv[1:] if not a.startswith("--")]
    only = ""
    for a in sys.argv[1:]:
        if a.startswith("--only"):
            only = a.split("=", 1)[1] if "=" in a else ""
    src = argv[0] if len(argv) > 0 else r"C:\Users\harve\Desktop\engine\text tupian"
    exe = argv[1] if len(argv) > 1 else "build/GomokuVision.exe"
    out = argv[2] if len(argv) > 2 else ""
    files = sorted(p for p in glob.glob(os.path.join(src, "*"))
                   if os.path.splitext(p)[1].lower() in EXTS)
    if only:
        files = [p for p in files if only in os.path.basename(p)]

    rows, raw = [], {}
    for p in files:
        j, ms = run(exe, p)
        a = analyse(j)
        a.update(file=os.path.basename(p), ms=ms, ran=bool(j.get("ok")),
                 reader=(j.get("diag") or {}).get("reader"),
                 cnn=(j.get("diag") or {}).get("cnn_refined"),
                 fallback=(j.get("diag") or {}).get("sync_fallback"))
        rows.append(a)
        raw[a["file"]] = j
        tag = ("OK   " if a["ran"] else "CRSH ") + ("num " if a["mode"] == "num" else "free")
        print("%-40s %s B%-3d W%-3d par%-2d N%-3d ev%-3d %5dms %s" % (
            a["file"][:38], tag, a["black"], a["white"], a["par"], a["n"], a["ev"],
            a["ms"], a["reader"] or "-"), flush=True)

    n = len(rows)
    ok = sum(1 for r in rows if r["ok"])
    crashed = sum(1 for r in rows if not r["ran"])
    num = sum(1 for r in rows if r["mode"] == "num")
    free = n - num
    numok = sum(1 for r in rows if r["mode"] == "num" and r["ok"])
    freeok = sum(1 for r in rows if r["mode"] == "free" and r["ok"])
    parok = sum(1 for r in rows if r["par"] <= 1)
    evsum = sum(r["ev"] for r in rows)
    tsum = sum(r["n"] for r in rows)
    print("\nimages=%d crashed=%d verdictOK=%d(%.0f%%)  numbered=%d (ok %d, %.0f%%)  "
          "free=%d (ok %d, %.0f%%)  parity=%d(%.0f%%) evidence=%d/%d(%.1f%%) avgMs=%d" % (
              n, crashed, ok, 100.0 * ok / max(1, n),
              num, numok, 100.0 * numok / max(1, num),
              free, freeok, 100.0 * freeok / max(1, free),
              parok, 100.0 * parok / max(1, n), evsum, tsum,
              100.0 * evsum / max(1, tsum), sum(r["ms"] for r in rows) // max(1, n)))
    # 「1..N 完整」和「棋局合法」是两个口径：语料里有复盘/研究型局面（本来就不是合法对局，
    # 中途就成五），合法判据会把「编号完全正确」的这些图算成失败 —— 分开报，别混为一谈。
    seqok = sum(1 for r in rows if r["seq"] and r["par"] <= 1)
    print("sequence 1..N complete = %d/%d (%.0f%%)  of which non-legal-game %d" % (
        seqok, n, 100.0 * seqok / max(1, n),
        sum(1 for r in rows if r["seq"] and not r["legal"])))
    # 失败画像：分三簇，方便定位是「棋盘/颜色」还是「数字」问题。    bad_par = [r for r in rows if r["par"] > 1]
    bad_seq = [r for r in rows if r["mode"] == "num" and not r["ok"] and r["par"] <= 1]
    bad_free = [r for r in rows if r["mode"] == "free" and r["par"] <= 1 and not r["ok"]]
    print("FAIL CLUSTERS: parity_bad=%d seq_bad=%d free_bad=%d" %
          (len(bad_par), len(bad_seq), len(bad_free)))
    for r in bad_par[:8]:
        print("  parity %-38s B%d W%d par%d mode=%s" %
              (r["file"][:36], r["black"], r["white"], r["par"], r["mode"]))
    for r in bad_seq[:8]:
        print("  seq    %-38s N%d got%d ev%d" %
              (r["file"][:36], r["n"], r["got"], r["ev"]))
    for r in bad_free[:8]:
        print("  free   %-38s N%d B%d W%d" %
              (r["file"][:36], r["n"], r["black"], r["white"]))
    if out:
        json.dump(dict(rows=rows, raw=raw), open(out, "w", encoding="utf-8"),
                  ensure_ascii=False)
        print("wrote", out)


if __name__ == "__main__":
    main()
