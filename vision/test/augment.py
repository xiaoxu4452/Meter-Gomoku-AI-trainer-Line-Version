"""把现有图库扩成「真实场景压力集」，用来量适应能力而不是量调参。

实际输入远不止裁好的棋盘图：手机拍屏、网页缩放、主题配色、侧栏/工具条、
压缩噪声、透视变形、边缘被裁掉一点。这里一次生成多套变体，保持每张图
仍在「19/15 路 + 手数」的同一命题下，好直接跑 bench2 比通过率。

usage: C:\\Python314\\python.exe test/augment.py [src] [dst] [limit]
"""
import glob
import os
import sys

EXT_DIR = r"C:\Users\harve\Desktop\engine\exe-dump\截图同步工具.exe_extracted"
sys.path.insert(0, EXT_DIR)
import cv2  # noqa: E402
import numpy as np  # noqa: E402

EXTS = (".jpg", ".jpeg", ".png", ".bmp", ".webp")


def read(path):
    buf = np.fromfile(path, dtype=np.uint8)
    return cv2.imdecode(buf, cv2.IMREAD_COLOR) if buf.size else None


def write(path, img, quality=92):
    ext = os.path.splitext(path)[1].lower()
    ok, buf = cv2.imencode(ext, img, [cv2.IMWRITE_JPEG_QUALITY, quality]
                           if ext in (".jpg", ".jpeg") else [cv2.IMWRITE_PNG_COMPRESSION, 3])
    if ok:
        buf.tofile(path)


def scale(img, f):
    return cv2.resize(img, None, fx=f, fy=f, interpolation=cv2.INTER_AREA if f < 1 else cv2.INTER_LINEAR)


def persp(img, k=0.06):
    h, w = img.shape[:2]
    src = np.float32([[0, 0], [w, 0], [w, h], [0, h]])
    dst = np.float32([[w * k, h * k * 0.5], [w * (1 - k * 0.4), h * k * 0.9],
                      [w * (1 - k * 0.6), h * (1 - k * 0.3)], [w * k * 0.7, h * (1 - k)]])
    m = cv2.getPerspectiveTransform(src, dst)
    return cv2.warpPerspective(img, m, (w, h), flags=cv2.INTER_LINEAR,
                              borderMode=cv2.BORDER_REPLICATE)


def photo(img):
    h, w = img.shape[:2]
    sc = max(w, h) / 900.0
    small = cv2.resize(img, (int(w / sc), int(h / sc)), interpolation=cv2.INTER_AREA)
    small = cv2.GaussianBlur(small, (0, 0), 1.1)
    noise = np.random.normal(0, 4.0, small.shape).astype(np.float32)
    small = np.clip(small.astype(np.float32) + noise, 0, 255).astype(np.uint8)
    out = cv2.resize(small, (w, h), interpolation=cv2.INTER_LINEAR)
    # 色温偏移（偏黄）+ 轻微暗角
    out = out.astype(np.float32) * np.float32([0.92, 0.98, 1.06])
    yy, xx = np.mgrid[0:h, 0:w]
    vig = 1.0 - 0.35 * (((xx - w / 2) ** 2 + (yy - h / 2) ** 2) / ((w / 2) ** 2 + (h / 2) ** 2))
    out = np.clip(out * vig[..., None], 0, 255).astype(np.uint8)
    return out


def gamma(img, g):
    lut = np.array([((i / 255.0) ** g) * 255 for i in range(256)]).astype(np.uint8)
    return cv2.LUT(img, lut)


def pad(img, panel=(38, 44, 52)):
    """贴到 16:9 深色窗口里，右侧留一条「工具栏」——测 framing 适应性。"""
    h, w = img.shape[:2]
    W = int(h * 16 / 9)
    if W <= w:
        W = int(w * 1.35)
    canvas = np.zeros((h, W, 3), np.uint8)
    canvas[:, :] = panel
    x = (W - w) // 4
    canvas[:, x:x + w] = img
    bar = int(W * 0.11)
    canvas[:, W - bar:] = (24, 28, 34)
    for k in range(6):
        y0 = int(h * (0.12 + 0.12 * k))
        cv2.rectangle(canvas, (W - bar + 8, y0), (W - 10, y0 + int(h * 0.06)), (70, 78, 92), -1)
    return canvas


def edge_crop(img, k=0.035):
    h, w = img.shape[:2]
    dy, dx = int(h * k), int(w * k)
    return img[dy:h - dy, dx:w - dx]


VARIANTS = {
    "scale60": lambda im: scale(im, 0.6),
    "scale150": lambda im: scale(im, 1.5),
    "persp": persp,
    "photo": photo,
    "gamma07": lambda im: gamma(im, 0.7),
    "gamma14": lambda im: gamma(im, 1.4),
    "pad": pad,
    "crop": edge_crop,
}


def main():
    src = sys.argv[1] if len(sys.argv) > 1 else r"C:\Users\harve\Desktop\engine\text tupian"
    dst = sys.argv[2] if len(sys.argv) > 2 else r"C:\Users\harve\Desktop\engine\tupian_aug"
    limit = int(sys.argv[3]) if len(sys.argv) > 3 else 30
    files = sorted(p for p in glob.glob(os.path.join(src, "*"))
                   if os.path.splitext(p)[1].lower() in EXTS)
    # 均匀抽样，别只取开头（开头全是同一天的截图）
    step = max(1, len(files) // limit)
    files = files[::step][:limit]
    n = 0
    for name, fn in VARIANTS.items():
        outdir = os.path.join(dst, name)
        os.makedirs(outdir, exist_ok=True)
        for p in files:
            img = read(p)
            if img is None:
                continue
            out = fn(img)
            ext = ".jpg" if name == "photo" else ".png"
            write(os.path.join(outdir, os.path.splitext(os.path.basename(p))[0] + ext), out,
                  quality=42 if name == "photo" else 92)
            n += 1
        print(name, len(files))
    print("total", n, "->", dst)


if __name__ == "__main__":
    main()
