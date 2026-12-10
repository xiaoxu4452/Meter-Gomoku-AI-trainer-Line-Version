import json, os, subprocess, sys

EXE = r"C:\Users\harve\Desktop\Meter-Gomoku-new\desktop-vision\build\GomokuVision.exe"
SRC = r"C:\Users\harve\Desktop\engine\text tupian"
D = [(1, 0), (0, 1), (1, 1), (1, -1)]


def longest(s, pt):
    best = 0
    for dx, dy in D:
        c = 1
        for k in (1, -1):
            i = 1
            while (pt[0] + dx * i * k, pt[1] + dy * i * k) in s:
                c += 1
                i += 1
        best = max(best, c)
    return best


for f in sys.argv[1:]:
    p = os.path.join(SRC, f)
    raw = subprocess.run([EXE, "--recognize-image", p, "--algo", "sync"],
                         capture_output=True).stdout.decode("utf8", "replace")
    j = json.loads(raw[raw.find("{"):])
    ms = sorted(j["moves"], key=lambda m: m["n"])
    B, W = set(), set()
    first = None
    for m in ms:
        own = B if m["n"] % 2 else W
        own.add((m["x"], m["y"]))
        r = longest(own, (m["x"], m["y"]))
        if r >= 5 and first is None:
            first = (m["n"], "run=%d" % r, "N=%d" % len(ms), "conf=%d" % m["conf"])
    print(f[:12], "first five:", first)
