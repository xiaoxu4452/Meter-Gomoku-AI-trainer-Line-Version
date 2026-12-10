"""用「截图同步工具」自己的算法跑同一批图，作为对比基准（head-to-head）。

它解包出来的 pyc 是 Python 3.14 的，本机 C:/Python314 + 包内 cv2 5.0.0 / numpy 2.5.2
可以直接 import —— 所以这不是复刻，是真身评分。
usage: C://Python314//python.exe test/bench_theirs.py [src_dir]
"""
import glob, json, os, sys, time

EXT = r"C:/Users/harve/Desktop/engine/exe-dump/截图同步工具.exe_extracted"
sys.path.insert(0, EXT)
import cv2  # noqa: E402
import numpy as _np  # noqa: E402


def imread_u(path):
    """cv2.imread 在 Windows 上啃不动中文路径，走 imdecode。"""
    buf = _np.fromfile(path, dtype=_np.uint8)
    return cv2.imdecode(buf, cv2.IMREAD_COLOR) if buf.size else None
from screenshot_board import recognize_board  # noqa: E402
from screenshot_numbers import recognize_numbers  # noqa: E402

EXTS = (".jpg", ".jpeg", ".png", ".bmp", ".webp")
DIRS = ((1, 0), (0, 1), (1, 1), (1, -1))


def five_at(pts):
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
    seq = sorted(moves, key=lambda m: m["n"])
    black, white = set(), set()
    for m in seq:
        own = black if (m["n"] % 2) else white
        own.add((m["x"], m["y"]))
        if m is not seq[-1] and five_at(own):
            return False
    return True


def analyse(stones, numbers):
    moves = [dict(x=x, y=y, n=n, conf=(1 if s is not None else 0))
             for (x, y, c) in stones
             for n, s in [(numbers.get((x, y)) or (None, None, None))[:2]]]
    moves = [m for m in moves if m["n"]]
    got = [m["n"] for m in moves]
    n = len(moves)
    seq = (len(got) == n and sorted(got) == list(range(1, n + 1))) if n else False
    legal = legal_game(moves) if seq else False
    black = sum(1 for (_, _, c) in stones if c == "B")
    white = sum(1 for (_, _, c) in stones if c == "W")
    par = abs(black - white)
    mode = "num" if got else "free"
    ok = (bool(seq and legal and par <= 1)) if mode == "num" else bool(len(stones) > 0 and par <= 1)
    return dict(n=n, got=len(got), seq=seq, legal=legal, mode=mode, ok=ok, par=par,
                black=black, white=white)


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else r"C:/Users/harve/Desktop/engine/text tupian"
    files = sorted(p for p in glob.glob(os.path.join(src, "*"))
                   if os.path.splitext(p)[1].lower() in EXTS)
    rows = []
    for p in files:
        t0 = time.time()
        try:
            img = imread_u(p)
            r = recognize_board(img, 19, 19) if img is not None else None
            if not r:
                a = dict(n=0, got=0, seq=False, legal=False, mode="free", ok=False, par=0,
                         black=0, white=0)
            else:
                grid, stones = r
                a = analyse(stones, recognize_numbers(img, grid, stones))
        except Exception as e:  # noqa: BLE001
            a = dict(n=0, got=0, seq=False, legal=False, mode="free", ok=False, par=0,
                     black=0, white=0, err=str(e)[:60])
        a.update(file=os.path.basename(p), ms=int((time.time() - t0) * 1000))
        rows.append(a)
        print("%-40s %s B%-3d W%-3d par%-2d N%-3d %5dms" % (
            a["file"][:38], "OK  " if a["ok"] else "FAIL", a["black"], a["white"],
            a["par"], a["n"], a["ms"]), flush=True)

    n = len(rows)
    ok = sum(1 for r in rows if r["ok"])
    num = sum(1 for r in rows if r["mode"] == "num")
    print("\n[THEIRS] images=%d verdictOK=%d(%.0f%%) numbered=%d(ok %d) parity=%d avgMs=%d" % (
        n, ok, 100.0 * ok / max(1, n), num,
        sum(1 for r in rows if r["mode"] == "num" and r["ok"]),
        sum(1 for r in rows if r["par"] <= 1), sum(r["ms"] for r in rows) // max(1, n)))
    json.dump(rows, open(r"C:/Users/harve/Desktop/engine/exe-dump/theirs_bench.json", "w",
                         encoding="utf-8"), ensure_ascii=False, indent=0)


if __name__ == "__main__":
    main()
