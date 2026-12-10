"""同几何 A/B：用我们 exe 定位出来的网格，喂给「截图同步工具」的数字识别器，
逐子对比手数读取。这样排掉棋盘定位差异，只比 OCR 本体。
usage: C://Python314//python.exe test/bench_ocr.py [src] [exe]
"""
import glob, json, os, subprocess, sys, time

EXT = r"C:/Users/harve/Desktop/engine/exe-dump/截图同步工具.exe_extracted"
sys.path.insert(0, EXT)
import cv2  # noqa: E402
import numpy as _np  # noqa: E402
from screenshot_board import Grid  # noqa: E402
from screenshot_numbers import recognize_numbers  # noqa: E402

EXTS = (".jpg", ".jpeg", ".png", ".bmp", ".webp")


def imread_u(p):
    buf = _np.fromfile(p, dtype=_np.uint8)
    return cv2.imdecode(buf, cv2.IMREAD_COLOR) if buf.size else None


def run_ours(exe, path):
    raw = subprocess.run([exe, "--recognize-image", path, "--algo", "sync"],
                         capture_output=True, timeout=240).stdout.decode("utf-8", "replace")
    return json.loads(raw[raw.find("{"):]) if "{" in raw else {}


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else r"C:/Users/harve/Desktop/engine/text tupian"
    exe = sys.argv[2] if len(sys.argv) > 2 else r"C:/Users/harve/Desktop/Meter-Gomoku-new/Meter Gomoku New/Vision/GomokuVision.exe"
    files = sorted(p for p in glob.glob(os.path.join(src, "*"))
                   if os.path.splitext(p)[1].lower() in EXTS)
    tot = agree = only_ours = only_th = disagree = 0
    ours_seq = th_seq = 0
    rows = []
    for p in files:
        j = run_ours(exe, p)
        g = j.get("geometry") or {}
        xs, ys = g.get("x_lines") or [], g.get("y_lines") or []
        if not xs or not ys or g.get("size", 0) < 5:
            rows.append(dict(file=os.path.basename(p), skip="no geometry"))
            continue
        n = g["size"]
        ours = {(m["x"], m["y"]): m["n"] for m in (j.get("moves") or []) if m.get("n")}
        img = imread_u(p)
        grid = Grid(float(xs[0]), float(ys[0]), float(xs[-1]), float(ys[-1]), n, n)
        stones = [(m["x"], m["y"], "B") for m in (j.get("black") or [])] + \
                 [(m["x"], m["y"], "W") for m in (j.get("white") or [])]
        try:
            raw = recognize_numbers(img, grid, stones)

            def pick(v):
                n = v if isinstance(v, int) else (v[0] if isinstance(v, (tuple, list)) else None)
                return n if isinstance(n, int) and n > 0 else None

            th = {k: pick(v) for k, v in raw.items()}
            th = {k: n for k, n in th.items() if n}
        except Exception as e:  # noqa: BLE001
            print("  ERR", os.path.basename(p), repr(e)[:70], flush=True)
            rows.append(dict(file=os.path.basename(p), skip="err:" + str(e)[:40]))
            continue
        both = set(ours) & set(th)
        tot += len(both)
        agree += sum(1 for k in both if ours[k] == th[k])
        only_ours += len(set(ours) - set(th))
        only_th += len(set(th) - set(ours))
        disagree += sum(1 for k in both if ours[k] != th[k])
        so = sorted(ours.values()) == list(range(1, len(ours) + 1)) and ours
        st = sorted(th.values()) == list(range(1, len(th) + 1)) and th
        ours_seq += 1 if so else 0
        th_seq += 1 if st else 0
        rows.append(dict(file=os.path.basename(p), n=len(stones), ours=len(ours), theirs=len(th),
                         agree=sum(1 for k in both if ours[k] == th[k]), both=len(both),
                         ours_seq=bool(so), theirs_seq=bool(st)))
    print("\n[OCR A/B on identical grid] stones_read_ours=%d theirs=%d" % (
        sum(r.get("ours", 0) for r in rows), sum(r.get("theirs", 0) for r in rows)))
    print("pairs=%d agree=%d(%.1f%%)  only_ours=%d only_theirs=%d  disagree=%d" % (
        tot, agree, 100.0 * agree / max(1, tot), only_ours, only_th, disagree))
    print("images with complete 1..N: ours=%d theirs=%d / %d" % (ours_seq, th_seq, len(rows)))
    json.dump(rows, open(r"C:/Users/harve/Desktop/engine/exe-dump/ocr_ab.json", "w",
                         encoding="utf-8"), ensure_ascii=False, indent=0)


if __name__ == "__main__":
    main()
