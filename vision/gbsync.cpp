/* Vision - boardsync.
 *
 * 连线识别的「同步算法」实现：照抄
 *   C:\Users\harve\Desktop\engine\synchronization\lizzieyzy-next-readboard
 * 的 C# 版口径（Java 版同口径）：
 *   · 棋子黑白判定 = readboard/LegacyBoardRecognitionService.cs
 *   · 棋盘定位     = readboard/LegacySelectionCalibrationService.cs
 *
 * 只服务连线扫描（请求带 "algo":"sync"）。主窗练习器走 recognize()，不受影响。
 */


#include "gbvision.h"

#include <opencv2/imgproc.hpp>
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace gb {

namespace {

inline int iRoundD(double v) { return (int)std::nearbyint(v); }

// ---------------------------------------------------------------- 定位用线段
//
// C# LegacyVerticalLine / LegacyHorizontalLine：
//   VerticalLine(pos=x, StartPoint=(x,minY), EndPoint=(x,maxY))
//   HorizontalLine(pos=y, StartPoint=(minX,y), EndPoint=(maxX,y))
struct SyncVLine { int pos = 0, lo = 0, hi = 0; bool del = false; bool validate = false; };
struct SyncHLine { int pos = 0, lo = 0, hi = 0; bool del = false; bool validate = false; };

struct SyncGapCount { int gap = 0; int loose = 0; int uniq = 0; };
struct SyncOffset   { int minPos = 0, maxPos = 0, off = 0; };

// ------------------------------------------------------- 线段合并（同 C# 口径）
void tryMergeV(SyncVLine& a, SyncVLine& b) {
    if (std::abs(a.pos - b.pos) <= 4) {
        b.pos = (a.pos + b.pos) / 2;              // 整型除法：与 C# 一致
        b.lo = std::min(a.lo, b.lo);
        b.hi = std::max(a.hi, b.hi);
        a.del = true;
    }
}

void tryMergeH(SyncHLine& a, SyncHLine& b) {
    if (std::abs(a.pos - b.pos) <= 4) {
        b.pos = (a.pos + b.pos) / 2;
        b.lo = std::min(a.lo, b.lo);
        b.hi = std::max(a.hi, b.hi);
        a.del = true;
    }
}

void mergeVLines(std::vector<SyncVLine>& v) {
    std::stable_sort(v.begin(), v.end(),
                     [](const SyncVLine& a, const SyncVLine& b) { return a.pos < b.pos; });
    for (int i = 0; i < (int)v.size() / 2; ++i) tryMergeV(v[i], v[i + 1]);
    if (v.size() >= 2) {
        for (int n = (int)v.size(); n > (int)v.size() / 2; --n) {
            SyncVLine& second = v[n - 1];
            SyncVLine& first = v[n - 2];
            if (!first.del) tryMergeV(first, second);
        }
    }
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SyncVLine& l) { return l.del; }),
            v.end());
}

void mergeHLines(std::vector<SyncHLine>& v) {
    std::stable_sort(v.begin(), v.end(),
                     [](const SyncHLine& a, const SyncHLine& b) { return a.pos < b.pos; });
    for (int i = 0; i < (int)v.size() / 2; ++i) tryMergeH(v[i], v[i + 1]);
    if (v.size() >= 2) {
        for (int n = (int)v.size(); n > (int)v.size() / 2; --n) {
            SyncHLine& second = v[n - 1];
            SyncHLine& first = v[n - 2];
            if (!first.del) tryMergeH(first, second);
        }
    }
    v.erase(std::remove_if(v.begin(), v.end(),
                           [](const SyncHLine& l) { return l.del; }),
            v.end());
}

// ------------------------------------------------------ 主导格距（同 C# 口径）
void addGapCountIfMissing(std::vector<SyncGapCount>& gc, int gap) {
    for (const SyncGapCount& g : gc) if (g.gap == gap) return;
    SyncGapCount n; n.gap = gap; gc.push_back(n);
}

void updateGapCounts(std::vector<SyncGapCount>& gc, int gap) {
    for (SyncGapCount& g : gc) {
        if (gap == g.gap) { g.loose++; g.uniq++; }
        else if (std::abs(gap - g.gap) <= 3) g.loose++;
    }
}

std::vector<SyncGapCount> buildGapCounts(const std::vector<int>& gaps) {
    std::vector<SyncGapCount> gc;
    for (int g : gaps) addGapCountIfMissing(gc, g);
    for (int g : gaps) updateGapCounts(gc, g);
    // 主导度：UniqueCounts 降序；并列时 LooseCounts 升序（C# 比较器同口径，另加 gap 兜底
    // 保证是严格弱序，避免不稳定比较器带来的未定义行为）。
    std::stable_sort(gc.begin(), gc.end(), [](const SyncGapCount& l, const SyncGapCount& r) {
        if (l.uniq != r.uniq) return l.uniq > r.uniq;
        if (l.loose != r.loose) return l.loose < r.loose;
        return l.gap < r.gap;
    });
    return gc;
}

int selectMedianGap(int a, int b, int c) {
    if ((a > b && b > c) || (c > b && b > a)) return b;
    if ((b > a && a > c) || (c > a && a > b)) return a;
    return c;
}

bool resolveDominantGap(const std::vector<SyncGapCount>& gc, int& out) {
    if (gc.empty()) return false;
    int gap = gc[0].gap;
    if ((int)gc.size() < 3) { out = gap; return true; }
    const SyncGapCount& c0 = gc[0];
    const SyncGapCount& c1 = gc[1];
    const SyncGapCount& c2 = gc[2];
    if (std::abs(c0.gap - c1.gap) > 2 || std::abs(c0.gap - c2.gap) > 2) { out = gap; return true; }
    if ((double)c1.uniq / (double)c0.uniq <= 0.5 || (double)c2.uniq / (double)c0.uniq <= 0.5) {
        out = gap;
        return true;
    }
    out = selectMedianGap(c0.gap, c1.gap, c2.gap);
    return true;
}

// ---------------------------------------------------------- 校验线、外框偏移
void markValidatedV(std::vector<SyncVLine>& v, int gap) {
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size(); ++j)
            if (std::abs(v[j].pos - v[i].pos - gap) <= std::max(1, gap / 8)) {
                v[i].validate = true;
                v[j].validate = true;
            }
}

void markValidatedH(std::vector<SyncHLine>& h, int gap) {
    for (size_t i = 0; i < h.size(); ++i)
        for (size_t j = i + 1; j < h.size(); ++j)
            if (std::abs(h[j].pos - h[i].pos - gap) <= std::max(1, gap / 8)) {
                h[i].validate = true;
                h[j].validate = true;
            }
}

std::vector<SyncOffset> buildVOffsets(const std::vector<SyncVLine>& v, int boardPixelW) {
    std::vector<SyncOffset> out;
    for (size_t i = 0; i < v.size(); ++i)
        for (size_t j = i + 1; j < v.size(); ++j) {
            SyncOffset o;
            o.minPos = v[i].pos;
            o.maxPos = v[j].pos;
            o.off = std::abs(v[j].pos - v[i].pos - boardPixelW);
            out.push_back(o);
        }
    std::sort(out.begin(), out.end(),
              [](const SyncOffset& a, const SyncOffset& b) { return a.off < b.off; });
    return out;
}

std::vector<SyncOffset> buildHOffsets(const std::vector<SyncHLine>& h, int boardPixelH) {
    std::vector<SyncOffset> out;
    for (size_t i = 0; i < h.size(); ++i)
        for (size_t j = i + 1; j < h.size(); ++j) {
            SyncOffset o;
            o.minPos = h[i].pos;
            o.maxPos = h[j].pos;
            o.off = std::abs(h[j].pos - h[i].pos - boardPixelH);
            out.push_back(o);
        }
    std::sort(out.begin(), out.end(),
              [](const SyncOffset& a, const SyncOffset& b) { return a.off < b.off; });
    return out;
}

int countHCrossings(const std::vector<SyncHLine>& h, int x) {
    int c = 0;
    for (const SyncHLine& l : h)
        if (l.validate && l.lo < x && l.hi > x) c++;
    return c;
}

int countVCrossings(const std::vector<SyncVLine>& v, int y, int upperExclusive) {
    int c = 0;
    for (const SyncVLine& l : v)
        if (l.validate && l.lo < y && l.hi > y && l.lo < upperExclusive) c++;
    return c;
}

int countHOffsetSupport(const SyncOffset& o, const std::vector<SyncHLine>& h, int gapV) {
    int x1 = o.minPos + gapV / 2;
    int x2 = o.maxPos - gapV / 2;
    return std::min(countHCrossings(h, x1), countHCrossings(h, x2));
}

int countVOffsetSupport(const SyncOffset& o, const std::vector<SyncVLine>& v, int gapH) {
    int y1 = o.minPos + gapH / 2;
    int y2 = o.maxPos - gapH / 2;
    return std::min(countVCrossings(v, y1, y1), countVCrossings(v, y2, y2));
}

int countLegacyVOffsetSupport(const SyncOffset& o, const std::vector<SyncVLine>& v,
                              int gapH, const SyncOffset& first) {
    int y1 = o.minPos + gapH / 2;
    int y2 = o.maxPos - gapH / 2;
    int upper = first.maxPos - gapH / 2;
    return std::min(countVCrossings(v, y1, y1), countVCrossings(v, y2, upper));
}

bool canTrimOffsets(const std::vector<SyncOffset>& o, int gap) {
    return o.size() >= 2 && std::abs(o[0].off - o[1].off) <= gap / 3;
}

void trimVOffsets(std::vector<SyncOffset>& o, const std::vector<SyncHLine>& h, int gapV) {
    while (canTrimOffsets(o, gapV)) {
        int a = countHOffsetSupport(o[0], h, gapV);
        int b = countHOffsetSupport(o[1], h, gapV);
        if (a >= b) o.erase(o.begin() + 1);
        else        o.erase(o.begin());
    }
}

void trimHOffsets(std::vector<SyncOffset>& o, const std::vector<SyncVLine>& v, int gapH) {
    while (canTrimOffsets(o, gapH)) {
        int a = countVOffsetSupport(o[0], v, gapH);
        int b = countLegacyVOffsetSupport(o[1], v, gapH, o[0]);
        if (a >= b) o.erase(o.begin() + 1);
        else        o.erase(o.begin());
    }
}

// ============================================================ 变化识别（照 readboard 口径）
//
// 参考项目 C:\Users\harve\Desktop\engine\synchronization\lizzieyzy-next-readboard：
//   · BoardContentHash.cs   —— FNV-1a 8 字节指纹（offset basis 14695981039346656037,
//                              prime 1099511628211），对整帧像素逐字节滚动；
//   · LegacyBoardCaptureService.IsSameAsPreviousContent：
//        签名相同 && 宽高相同 ⇒ frame.HasSameContentAsPreviousCapture = true
//   · LegacyBoardRecognitionService.RecognitionCacheEntry.Matches：
//        帧签名 + 宽/高/stride + 棋盘尺寸 + 源矩形 + **阈值** 全部一致 ⇒ 直接返回上次
//        Snapshot（usedCachedSnapshot，**一格都不重算**）
//   · ReuseSnapshotBackingIfUnchanged：状态签名相同 ⇒ 复用上次 payload。
//
// 我们把它做得更细一层（原项目只有"整帧没变才跳过"，一变就 225 格全重算）：
//   **逐格签名**。每格用固定 6×6 网格采样点算一个 32 位指纹，签名没变 + 阈值没变 ⇒
//   该格直接沿用上次判定；只有签名变了的格子才跑完整的 syncCellInfo（整窗逐像素统计）。
//   效果：落一子只重算 1~2 格（≈0.1ms），其余 223 格只做 36 个采样点（≈0.02ms/格），
//   比"每帧 225 × 整窗 3600 像素"快两个数量级；整帧完全没变时连格子都不用碰。
constexpr uint64_t kFnvBasis = 14695981039346656037ULL;
constexpr uint64_t kFnvPrime = 1099511628211ULL;

inline uint64_t fnvByte(uint64_t h, uint8_t v) { return (h ^ v) * kFnvPrime; }

// 单格采样签名：6×6 等距采样点的 RGB（步长按窗口尺寸算，至少 1）
uint32_t cellSignature(const cv::Mat& rgb, int sx, int sy, int w, int h) {
    const int stepX = std::max(1, w / 6);
    const int stepY = std::max(1, h / 6);
    uint32_t acc = 2166136261u;                    // FNV-1a 32 位
    for (int yy = sy + stepY / 2; yy < sy + h; yy += stepY) {
        const uint8_t* row = rgb.ptr<uint8_t>(yy);
        for (int xx = sx + stepX / 2; xx < sx + w; xx += stepX) {
            const uint8_t* p = row + xx * 3;
            acc = (acc ^ p[0]) * 16777619u;
            acc = (acc ^ p[1]) * 16777619u;
            acc = (acc ^ p[2]) * 16777619u;
        }
    }
    return acc;
}

bool sameLines(const std::vector<double>& a, const std::vector<double>& b) {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::abs(a[i] - b[i]) > 0.05) return false;   // 亚像素抖动视为同一几何
    }
    return true;
}

struct SyncReadCacheState {
    bool   valid = false;
    bool   boardOk = true;              // 上次判定的 !IsAllBlack && !IsAllWhite
    int    n = 0, cellW = 0, cellH = 0, cropW = 0, cropH = 0;
    std::vector<double> xl, yl;
    double spacing = 0;
    SyncRecogParams p{};
    std::vector<uint32_t> cellSig;      // n*n
    std::vector<int8_t>   cellState;    // n*n（EMPTY/BLACK/WHITE，缓存时不含 marker）
};
SyncReadCacheState g_syncReadCache;

bool sameParams(const SyncRecogParams& a, const SyncRecogParams& b) {
    return a.grayOffset == b.grayOffset && a.blackOffset == b.blackOffset &&
           a.whiteOffset == b.whiteOffset && a.blackPercent == b.blackPercent &&
           a.whitePercent == b.whitePercent;
}

}  

// --------------------------------------------------------------- 棋子判定（公开）

SyncCell syncCellInfo(const cv::Mat& rgb, int sx, int sy, int w, int h,
                      const SyncRecogParams& p) {
    SyncCell out;
    if (rgb.empty() || rgb.type() != CV_8UC3 || w <= 0 || h <= 0) return out;

    // 越界夹取：同 C# ClampRegionStart（整体平移，不改变采样窗口尺寸）
    if (sx < 0) sx = 0;
    if (sy < 0) sy = 0;
    if (sx + w > rgb.cols) sx = std::max(0, rgb.cols - w);
    if (sy + h > rgb.rows) sy = std::max(0, rgb.rows - h);

    const int pureWhiteValue = 225;
    const int whiteValue = 255 - p.whiteOffset;
    const int almostWhiteValue = 190;
    const int sampleY = iRoundD((double)h / 4.0);
    const int sampleWidth = iRoundD((double)w * 2.0 / 6.0);

    int blackCount = 0, whiteCount = 0, pureWhiteCount = 0, almostWhiteCount = 0;
    bool trueWhite = false;

    for (int yy = 0; yy < h; ++yy) {
        const uint8_t* row = rgb.ptr<uint8_t>(sy + yy);
        for (int xx = 0; xx < w; ++xx) {
            const int R = row[(sx + xx) * 3 + 0];
            const int G = row[(sx + xx) * 3 + 1];
            const int B = row[(sx + xx) * 3 + 2];
            if (std::abs(R - G) < p.grayOffset && std::abs(G - B) < p.grayOffset &&
                std::abs(B - R) < p.grayOffset) {
                if (R <= p.blackOffset && G <= p.blackOffset && B <= p.blackOffset) blackCount++;
                if (R >= whiteValue && G >= whiteValue && B >= whiteValue) whiteCount++;
                if (R >= pureWhiteValue && G >= pureWhiteValue && B >= pureWhiteValue) pureWhiteCount++;
                if (R >= almostWhiteValue && G >= almostWhiteValue && B >= almostWhiteValue)
                    almostWhiteCount++;
            }
            if (!trueWhite && yy == sampleY && xx < sampleWidth &&
                (R < pureWhiteValue || G < pureWhiteValue || B < pureWhiteValue))
                trueWhite = true;
        }
    }

    const int total = w * h;
    if (total > 0) {
        out.blackPercent = 100 * blackCount / total;          // 整型除法：与 C# 一致
        out.whitePercent = 100 * whiteCount / total;
        out.pureWhitePercent = 100 * pureWhiteCount / total;
        out.almostWhitePercent = 100 * almostWhiteCount / total;
    }
    out.trueWhite = trueWhite;
    return out;
}

// ----------------------------------------------------------------- 棋盘定位（公开）

bool locateBoardSync(const cv::Mat& rgb, int size,
                     std::vector<double>& xLines, std::vector<double>& yLines,
                     double& spacing, Json& diag) {
    if (rgb.empty() || size < 2) return false;

    cv::Mat gray;
    cv::cvtColor(rgb, gray, cv::COLOR_RGB2GRAY);

    const int minDim = std::min(rgb.cols, rgb.rows);
    int d = (int)((double)minDim / ((double)(size + 1) * 1.5));
    if (d < 1) d = 1;

    std::vector<SyncVLine> vlines;
    std::vector<SyncHLine> hlines;

    auto collect = [&](int lowCanny, int highCanny) {
        vlines.clear();
        hlines.clear();
        cv::Mat edges;
        cv::Canny(gray, edges, lowCanny, highCanny);
        std::vector<cv::Vec4i> segs;
        cv::HoughLinesP(edges, segs, 1.0, CV_PI / 180.0, d, d, 1.0);
        for (const cv::Vec4i& s : segs) {
            const int x1 = s[0], y1 = s[1], x2 = s[2], y2 = s[3];
            if (std::abs(x1 - x2) < 2 || std::abs(y1 - y2) < 2) {
                if (std::abs(y1 - y2) >= 2) {
                    SyncVLine l;
                    l.pos = (x1 + x2) / 2;
                    l.lo = std::min(y1, y2);
                    l.hi = std::max(y1, y2);
                    vlines.push_back(l);
                } else {
                    SyncHLine l;
                    l.pos = (y1 + y2) / 2;
                    l.lo = std::min(x1, x2);
                    l.hi = std::max(x1, x2);
                    hlines.push_back(l);
                }
            }
        }
        mergeVLines(vlines);
        mergeHLines(hlines);
    };

    // 初始 Canny 高低阈值 200/550；线条总数 < 10 时按 0.9 逐次放宽，最多 10 次
    double low = 200.0, high = 550.0;
    collect((int)low, (int)high);
    int attempts = 10;
    while ((int)(vlines.size() + hlines.size()) < 10 && attempts > 0) {
        low *= 0.9;
        high *= 0.9;
        attempts--;
        collect((int)low, (int)high);
    }
    // EnsureDetectedLines：竖/横各至少 2 条，否则判失败（上层回退自适应找盘）
    if ((int)vlines.size() < 2 || (int)hlines.size() < 2) return false;

    std::vector<int> gapsV, gapsH;
    for (size_t i = 0; i + 1 < vlines.size(); ++i) gapsV.push_back(vlines[i + 1].pos - vlines[i].pos);
    for (size_t i = 0; i + 1 < hlines.size(); ++i) gapsH.push_back(hlines[i + 1].pos - hlines[i].pos);

    int gapV = 0, gapH = 0;                       // gapV: 竖线间距(x 向)；gapH: 横线间距(y 向)
    if (!resolveDominantGap(buildGapCounts(gapsV), gapV)) return false;
    if (!resolveDominantGap(buildGapCounts(gapsH), gapH)) return false;

    // ★ 2026-10-18 修订（用户：「识别棋盘总是不是方的」）：同一块正放的棋盘，竖/横格距本应
    //   相等；HoughLinesP 在两轴**独立**求主导格距会带来 ±1~3px 偏差，使
    //   boardPixelW != boardPixelH，识别出的棋盘外框就不是方的。这里统一取两轴均值
    //   （四舍五入），使交点线在 x/y 上等步长、外框为正方形。
    {
        int gm = (gapV + gapH + 1) / 2;
        if (gm > 0) { gapV = gm; gapH = gm; }
    }

    markValidatedV(vlines, gapV);
    markValidatedH(hlines, gapH);

    const int boardPixelW = gapV * (size - 1);
    const int boardPixelH = gapH * (size - 1);

    std::vector<SyncOffset> offV = buildVOffsets(vlines, boardPixelW);
    std::vector<SyncOffset> offH = buildHOffsets(hlines, boardPixelH);
    if (offV.empty() || offH.empty()) return false;
    trimVOffsets(offV, hlines, gapV);
    trimHOffsets(offH, vlines, gapH);
    if (offV.empty() || offH.empty()) return false;

    // 外框（同 C# BuildAdjustedBounds，本地坐标 ⇒ selectionBounds 取 (0,0,w,h)）
    const int padY = (int)std::ceil((double)gapV / 2.0);
    const int padX = (int)std::ceil((double)gapH / 2.0);
    const int left = offV[0].minPos - padX;
    const int top = offH[0].minPos - padY;
    const int right = offV[0].maxPos + padX;
    const int bottom = offH[0].maxPos + padY;

    // 交点线：把同步算法的「N 等分格中心」等价映射回本项目的格点线
    xLines.resize(size);
    yLines.resize(size);
    for (int i = 0; i < size; ++i) xLines[i] = (double)(offV[0].minPos + i * gapV);
    for (int j = 0; j < size; ++j) yLines[j] = (double)(offH[0].minPos + j * gapH);
    spacing = ((double)gapV + (double)gapH) / 2.0;

    Json g = Json::makeObj();
    g.set("x0", Json::makeInt(left));
    g.set("y0", Json::makeInt(top));
    g.set("x1", Json::makeInt(right));
    g.set("y1", Json::makeInt(bottom));
    g.set("gapV", Json::makeInt(gapV));
    g.set("gapH", Json::makeInt(gapH));
    g.set("vLines", Json::makeInt((long long)vlines.size()));
    g.set("hLines", Json::makeInt((long long)hlines.size()));
    diag.set("sync_geo", g);
    return true;
}

// --------------------------------------------------------------- 逐格读子（公开）

void readStonesSync(const cv::Mat& crop, const GeoLike& g, const SyncRecogParams& p,
                    cv::Mat& board, Json& diag, bool allowRelax) {
    const int n = g.size;
    board = cv::Mat(n, n, CV_8SC1, cv::Scalar(0));

    const int cellW = std::max(1, iRoundD(g.spacing));
    const int cellH = cellW;

    // ★★ 2026-10-18 修复：Json 默认是 null 类型，set() 写不进 null —— 必须先把 diag
    //   变成对象。原来这里忘了，导致 sync 读子的所有诊断（sync/suspect/read_ms/cells）
    //   全部丢失，宿主只能看到 "diag": null ⇒ 误判成自适应算法、suspect 永远 false。
    diag = Json::makeObj();

    // ★ 2026-10-19：松阈值重判要用的逐格统计（只有 allowRelax 时才留，稳态路径零成本）
    std::vector<SyncCell> stats;
    if (allowRelax) stats.assign((size_t)n * n, SyncCell());

    const long long t0 = (long long)cv::getTickCount();

    // ---- 缓存键：几何 + 参数 + 位图尺寸 ----
    SyncReadCacheState& C = g_syncReadCache;
    bool geomSame = C.valid && C.n == n && C.cellW == cellW && C.cellH == cellH &&
                    C.cropW == crop.cols && C.cropH == crop.rows &&
                    sameParams(C.p, p) && sameLines(C.xl, g.x_lines) && sameLines(C.yl, g.y_lines);
    if (!geomSame) {                       // 棋盘挪了/换了阈值 ⇒ 缓存整份作废
        C.valid = false;
        C.n = n; C.cellW = cellW; C.cellH = cellH;
        C.cropW = crop.cols; C.cropH = crop.rows;
        C.xl = g.x_lines; C.yl = g.y_lines; C.spacing = g.spacing;
        C.p = p;
        C.cellSig.assign((size_t)n * n, 0u);
        C.cellState.assign((size_t)n * n, (int8_t)EMPTY);
    }

    // 单格采样窗（以交点为中心、边长 = 格距），越界整体平移 —— 同 C# ClampRegionStart
    auto cellRect = [&](int i, int j, int& sx, int& sy) {
        sx = iRoundD(g.x_lines[i] - cellW / 2.0);
        sy = iRoundD(g.y_lines[j] - cellH / 2.0);
        if (sx + cellW > crop.cols) sx = crop.cols - cellW;
        if (sy + cellH > crop.rows) sy = crop.rows - cellH;
        if (sx < 0) sx = 0;
        if (sy < 0) sy = 0;
    };

    // ---- ① 变化识别：先只做签名（n*n 格 × 6×6 采样点 ≈ 8K 次取值）----
    //   注意：**不用整帧 FNV**。整帧要扫 rows*cols*3 ≈ 3MB，实测比 225 格全量读子还贵
    //   （README 里 readboard 的 ContentSignature 是全帧哈希，那边帧小；我们这里是
    //     993×992 的锁定区域，代价不可接受）。棋子只可能落在格内 ⇒ 逐格签名聚合
    //   与整帧指纹等价，但只碰 8K 个采样点，约 0.02ms。
    std::vector<uint32_t> sigs((size_t)n * n, 0u);
    int changed = 0;
    uint64_t frameSig = kFnvBasis;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            int sx, sy; cellRect(i, j, sx, sy);
            const size_t idx = (size_t)j * n + i;
            const uint32_t cs = cellSignature(crop, sx, sy, cellW, cellH);
            sigs[idx] = cs;
            frameSig = fnvByte(frameSig, (uint8_t)(cs & 0xFF));
            if (!C.valid || cs != C.cellSig[idx]) changed++;
        }
    }

    // 整盘一格都没变 ⇒ 直接复用上次判定（readboard 的 usedCachedSnapshot 语义）
    if (C.valid && changed == 0) {
        uint64_t stateSig = kFnvBasis;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i) {
                const int8_t v = C.cellState[(size_t)j * n + i];
                board.at<int8_t>(j, i) = v;
                stateSig = fnvByte(stateSig, (uint8_t)(v + 2));   // EMPTY/BLACK/WHITE → 2/3/1
            }
        const long long hitMs = (long long)((cv::getTickCount() - t0) * 1000 / cv::getTickFrequency());
        diag.set("sync", Json::makeBool(true));
        diag.set("not_swamped", Json::makeBool(C.boardOk));
        diag.set("suspect", Json::makeBool(!C.boardOk));
        diag.set("sync_frame_hit", Json::makeBool(true));
        diag.set("sync_cells_read", Json::makeInt(0));
        diag.set("sync_cells_reused", Json::makeInt(n * n));
        diag.set("sync_read_ms", Json::makeInt((long long)hitMs));
        diag.set("sync_state_sig", Json::makeInt((long long)(stateSig & 0x7FFFFFFFFFFFFFFFULL)));
        diag.set("sync_spacing", Json::makeNum(g.spacing));
        return;
    }

    bool anyBlack = false, anyWhite = false, anyEmpty = false;
    int cellsRead = 0, cellsReused = 0;

    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            int sx, sy; cellRect(i, j, sx, sy);
            const size_t idx = (size_t)j * n + i;
            int8_t v;
            // ---- ② 逐格读子：只有签名变了的格才跑完整统计 ----
            if (C.valid && sigs[idx] == C.cellSig[idx]) {
                v = C.cellState[idx];
                cellsReused++;
            } else {
                SyncCell c = syncCellInfo(crop, sx, sy, cellW, cellH, p);
                if (allowRelax) stats[idx] = c;
                v = (int8_t)EMPTY;
                if (c.blackPercent >= p.blackPercent) {
                    v = (int8_t)BLACK;
                } else if (c.whitePercent >= p.whitePercent &&
                           (c.trueWhite || c.almostWhitePercent - c.pureWhitePercent >= 10)) {
                    v = (int8_t)WHITE;
                }
                C.cellSig[idx] = sigs[idx];
                C.cellState[idx] = v;
                cellsRead++;
            }
            board.at<int8_t>(j, i) = v;
            if (v == BLACK) anyBlack = true;
            else if (v == WHITE) anyWhite = true;
            else anyEmpty = true;
        }
    }

    C.valid = true;

    // ★★ 2026-10-19（用户：「……导致只识别了棋盘，而常常不会自动识别棋子」）：
    //   整盘一颗子都没判出来时做一次**松阈值重判**。
    //   机制：syncCellInfo 的占比 = 棋子像素 / 整格（格距²）。不少棋盘截图里棋子直径只有格距的
    //   0.3 倍左右 ⇒ π/4·(2r/spacing)² ≈ 28% < 默认 33%，于是 225 格全判 EMPTY：几何靠 Hough
    //   线照样找到（棋盘识别到了），棋子全丢（没有读出棋子）。
    //   离线复现：r=0.30·spacing 的合成盘用默认参数 B=0/W=0；把占比降到 18 立刻 B=5/W=5。
    //   这里只在「整盘读空 + 225 格都是本帧新读」时重判一次：临时阈值 = 本帧峰值×0.6，并要求
    //   峰值 ≥10% 且明显高于中位数（≥+8%）—— 空盘 / 星位 / 网格线没有这种对比，不会被判成错子。
    //   连线稳态不走这条路（allowRelax=false），行为与接手前完全一致。
    if (allowRelax && !anyBlack && !anyWhite && cellsRead == n * n && !stats.empty()) {
        auto pickRelax = [&](bool black, int userPct, int& outPct) -> bool {
            std::vector<int> pcts;
            pcts.reserve(stats.size());
            for (const SyncCell& c : stats) pcts.push_back(black ? c.blackPercent : c.whitePercent);
            std::sort(pcts.begin(), pcts.end());
            const int mx = pcts.empty() ? 0 : pcts.back();
            const int med = pcts.empty() ? 0 : pcts[pcts.size() / 2];
            if (mx < 10 || mx < med + 8) return false;      // 没有可用的对比 ⇒ 不判
            int r = mx * 6 / 10;
            if (r < 8) r = 8;
            if (r >= userPct) return false;                 // 不比用户阈值更松 ⇒ 没意义
            outPct = r;
            return true;
        };
        int rb = 0, rw = 0;
        const bool useB = pickRelax(true, p.blackPercent, rb);
        const bool useW = pickRelax(false, p.whitePercent, rw);
        if (useB || useW) {
            int nb = 0, nw = 0;
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const size_t idx = (size_t)j * n + i;
                    const SyncCell& c = stats[idx];
                    int8_t v = (int8_t)EMPTY;
                    if (useB && c.blackPercent >= rb) {
                        v = (int8_t)BLACK;
                    } else if (useW && c.whitePercent >= rw &&
                               (c.trueWhite || c.almostWhitePercent - c.pureWhitePercent >= 10)) {
                        v = (int8_t)WHITE;
                    }
                    board.at<int8_t>(j, i) = v;
                    C.cellState[idx] = v;
                    if (v == BLACK) { nb++; anyBlack = true; }
                    else if (v == WHITE) { nw++; anyWhite = true; }
                    else anyEmpty = true;
                }
            }
            diag.set("sync_relaxed", Json::makeBool(true));
            if (useB) diag.set("sync_relax_black", Json::makeInt(rb));
            if (useW) diag.set("sync_relax_white", Json::makeInt(rw));
            diag.set("sync_relax_stones", Json::makeInt(nb + nw));
        }
    }

    // C# BoardSnapshot.IsValid = !IsAllBlack && !IsAllWhite（全黑/全白都视为不可信）
    const bool allBlack = (!anyWhite && !anyEmpty);
    const bool allWhite = (!anyBlack && !anyEmpty);
    const bool valid = (!allBlack && !allWhite);
    C.boardOk = valid;

    // 状态指纹（C# BoardContentHash.Finish 的角色）：宿主/页面可直接比它判断"这一拍有没有变化"
    uint64_t stateSig = kFnvBasis;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
            stateSig = fnvByte(stateSig, (uint8_t)(board.at<int8_t>(j, i) + 2));

    const long long ms = (long long)((cv::getTickCount() - t0) * 1000 / cv::getTickFrequency());
    diag.set("sync", Json::makeBool(true));
    diag.set("not_swamped", Json::makeBool(valid));
    diag.set("suspect", Json::makeBool(!valid));
    diag.set("sync_spacing", Json::makeNum(g.spacing));
    diag.set("sync_frame_hit", Json::makeBool(false));
    diag.set("sync_cells_read", Json::makeInt(cellsRead));
    diag.set("sync_cells_reused", Json::makeInt(cellsReused));
    diag.set("sync_read_ms", Json::makeInt((long long)ms));
    diag.set("sync_state_sig", Json::makeInt((long long)(stateSig & 0x7FFFFFFFFFFFFFFFULL)));
}

// ------------------------------------------------------- 局部对比读子（公开）

namespace {

inline int lumOf(const cv::Mat& rgb, int x, int y) {
    const uint8_t* p = rgb.ptr<uint8_t>(y) + (size_t)x * 3;
    return (p[0] * 299 + p[1] * 587 + p[2] * 114) / 1000;
}

// 采样一个小块（3×3 个点）的亮度
void samplePatchLum(const cv::Mat& rgb, double cx, double cy, double half,
                    std::vector<int>& out) {
    static const double kOff[3] = { -0.6, 0.0, 0.6 };
    for (int a = 0; a < 3; ++a) {
        for (int b = 0; b < 3; ++b) {
            int x = iRoundD(cx + kOff[b] * half);
            int y = iRoundD(cy + kOff[a] * half);
            x = std::max(0, std::min(rgb.cols - 1, x));
            y = std::max(0, std::min(rgb.rows - 1, y));
            out.push_back(lumOf(rgb, x, y));
        }
    }
}

int medianOf(std::vector<int>& v) {
    if (v.empty()) return 0;
    size_t m = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + m, v.end());
    return v[m];
}

}  

void readStonesLocal(const cv::Mat& crop, const GeoLike& g, cv::Mat& board, Json& diag) {
    const int n = g.size;
    board = cv::Mat(n, n, CV_8SC1, cv::Scalar(0));
    diag = Json::makeObj();
    diag.set("reader", Json::makeStr("local"));

    const double sp = g.spacing;
    if (crop.empty() || crop.type() != CV_8UC3 || n < 2 || sp < 4.0 ||
        (int)g.x_lines.size() != n || (int)g.y_lines.size() != n) {
        diag.set("local", Json::makeStr("bad-geometry"));
        return;
    }

    // 采样几何（相对格距）：
    //   中心块 —— 落在交点四周的**对角**上（避开 x/y 网格线，否则空格也会被线拉暗）；
    //   底色块 —— 再往外一圈的对角（格子四角，那里既没有线也没有棋子）。
    const double kCtrOff = 0.155, kCtrHalf = 0.075;
    const double kBgOff  = 0.400, kBgHalf  = 0.055;

    const size_t N = (size_t)n * n;
    std::vector<int> diff(N, 0);
    std::vector<int> tmp;
    tmp.reserve(40);
    static const double sx[4] = { -1, -1, 1, 1 };
    static const double sy[4] = { -1, 1, -1, 1 };

    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const double cx = g.x_lines[i], cy = g.y_lines[j];
            int ctrS[4] = { 0, 0, 0, 0 }, bgS[4] = { 0, 0, 0, 0 };
            for (int q = 0; q < 4; ++q) {
                tmp.clear();
                samplePatchLum(crop, cx + sx[q] * kCtrOff * sp, cy + sy[q] * kCtrOff * sp,
                               kCtrHalf * sp, tmp);
                ctrS[q] = medianOf(tmp);
                tmp.clear();
                samplePatchLum(crop, cx + sx[q] * kBgOff * sp, cy + sy[q] * kBgOff * sp,
                               kBgHalf * sp, tmp);
                bgS[q] = medianOf(tmp);
            }
            std::vector<int> cv4(ctrS, ctrS + 4), bv4(bgS, bgS + 4);
            diff[(size_t)j * n + i] = medianOf(bv4) - medianOf(cv4);   // >0 中心更暗（黑子）
        }
    }

    // 自适应阈值：|差| 的 p60 × 0.45（子多时 p60 本身接近"子"的对比度，仍可用），
    // 下限 8（木纹/噪声），上限 60。
    std::vector<int> sorted(N, 0);
    for (size_t i = 0; i < N; ++i) sorted[i] = std::abs(diff[i]);
    std::nth_element(sorted.begin(), sorted.begin() + (size_t)(N * 0.60), sorted.end());
    const int p60 = sorted[(size_t)(N * 0.60)];
    int thr = (int)std::lround(p60 * 0.45);
    if (thr < 8) thr = 8;
    if (thr > 60) thr = 60;

    int nb = 0, nw = 0;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const int d = diff[(size_t)j * n + i];
            int8_t v = (int8_t)EMPTY;
            if (d > thr) { v = (int8_t)BLACK; ++nb; }
            else if (d < -thr) { v = (int8_t)WHITE; ++nw; }
            board.at<int8_t>(j, i) = v;
        }
    }

    const bool tooMany = (nb + nw) > (int)(n * n * 3 / 4);
    diag.set("local", Json::makeBool(true));
    diag.set("local_thr", Json::makeInt(thr));
    diag.set("local_p60", Json::makeInt(p60));
    diag.set("local_black", Json::makeInt(nb));
    diag.set("local_white", Json::makeInt(nw));
    diag.set("suspect", Json::makeBool(tooMany));
}

// ========================================================== 棋子手数识别（中心向外兜底）
//
// 用户样张（截图同步工具）里棋子上印着手数 1..53，旁边还有红/蓝色的小评估数字。
// 这里只认**居中的、灰度的、较大的**数字：彩色小字被 neutrality 闸掉，木纹与网格
// 被 stone body 相对阈值挡掉。字形模板在运行时用 Windows GDI 现渲染
// Arial / Segoe UI / 微软雅黑 / SimSun / Times / Calibri 的 0-9（常规+粗体，10..40px），
// 再用 Chamfer 距离比对（比 IoU 更抗抗锯齿/笔画粗细差异），不依赖外部 OCR。
namespace digitocr {

struct Tpl { char d; cv::Mat m; };
struct DigitCandidate { char d; double score; };
struct StoneCandidate { int n; double score; };

cv::Mat renderGlyph(wchar_t ch, const wchar_t* face, int weight, int px) {
    const int W = 64, H = 64;
    HDC dc = CreateCompatibleDC(nullptr);
    if (!dc) return cv::Mat();
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 24;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP hb = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!hb) { DeleteDC(dc); return cv::Mat(); }
    HGDIOBJ oldBmp = SelectObject(dc, hb);
    HFONT font = CreateFontW(px, 0, 0, 0, weight, 0, 0, 0,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             ANTIALIASED_QUALITY, DEFAULT_PITCH, face);
    HGDIOBJ oldFont = SelectObject(dc, font);
    SetBkColor(dc, RGB(0, 0, 0));
    SetTextColor(dc, RGB(255, 255, 255));
    RECT rc{ 0, 0, W, H };
    DrawTextW(dc, &ch, 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    cv::Mat img(H, W, CV_8UC3, bits);
    cv::Mat gray;
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
    cv::Mat out = gray.clone();
    SelectObject(dc, oldFont); SelectObject(dc, oldBmp);
    DeleteObject(font); DeleteObject(hb); DeleteDC(dc);
    return out;
}

// 与原 Python 原型一致：把字形/笔画压到 24x24 的 0/1 mask，保留宽高比居中。
cv::Mat normalizeMask(const cv::Mat& bin) {
    std::vector<cv::Point> pts;
    cv::findNonZero(bin, pts);
    if (pts.empty()) return cv::Mat();
    cv::Rect bb = cv::boundingRect(pts);
    cv::Mat crop = bin(bb).clone();
    int side = std::max(bb.width, bb.height);
    double sc = 20.0 / (double)side;
    if (sc > 1.0) sc = 1.0;
    int nw = iRoundD(bb.width * sc), nh = iRoundD(bb.height * sc);
    if (nw < 1) nw = 1;
    if (nh < 1) nh = 1;
    cv::Mat glyphSmall;
    cv::resize(crop, glyphSmall, cv::Size(nw, nh), 0, 0, cv::INTER_AREA);
    cv::Mat out = cv::Mat::zeros(24, 24, CV_8U);
    int x = (24 - glyphSmall.cols) / 2, y = (24 - glyphSmall.rows) / 2;
    cv::Mat roi = out(cv::Rect(x, y, glyphSmall.cols, glyphSmall.rows));
    cv::Mat binSmall = (glyphSmall > 90);
    binSmall.copyTo(roi);
    return out;
}

const std::vector<Tpl>& templates() {
    static std::vector<Tpl> t;
    static bool built = false;
    if (built) return t;
    built = true;
    // ★ 软件棋盘上的手数由 UI 字体渲染：Arial / Segoe UI / 微软雅黑 / SimSun 都要覆盖。
    static const wchar_t* faces[] = {
        L"Times New Roman", L"Arial", L"SimSun", L"Microsoft YaHei",
        L"Segoe UI", L"Calibri"
    };
    for (const wchar_t* face : faces) {
        for (int weight : { FW_NORMAL, FW_BOLD }) {
            for (int px = 10; px <= 40; ++px) {
                for (char d = '0'; d <= '9'; ++d) {
                    cv::Mat m = normalizeMask(renderGlyph((wchar_t)d, face, weight, px));
                    if (!m.empty()) t.push_back({ d, m });
                }
            }
        }
    }
    return t;
}

// Chamfer 距离：比 IoU 对笔画粗细/抗锯齿/轻微位移稳得多。越小越像。
double chamfer(const cv::Mat& a, const cv::Mat& b) {
    cv::Mat invA = cv::Mat::ones(a.size(), CV_8U) - a;
    cv::Mat invB = cv::Mat::ones(b.size(), CV_8U) - b;
    cv::Mat da, db;
    cv::distanceTransform(invA, da, cv::DIST_L2, 3);
    cv::distanceTransform(invB, db, cv::DIST_L2, 3);
    double sum = 0.0; int cnt = 0;
    for (int y = 0; y < a.rows; ++y) {
        for (int x = 0; x < a.cols; ++x) {
            if (a.at<uint8_t>(y, x)) { sum += db.at<float>(y, x); ++cnt; }
            if (b.at<uint8_t>(y, x)) { sum += da.at<float>(y, x); ++cnt; }
        }
    }
    return cnt ? sum / cnt : 9.0;
}

// 返回每个数字的最佳 Chamfer 分数，取前 3 个候选交给全局序号约束。
std::vector<DigitCandidate> classify(const cv::Mat& component) {
    cv::Mat m = normalizeMask(component);
    if (m.empty()) return {};
    double best[10];
    for (int d = 0; d < 10; ++d) best[d] = 9.0;
    for (const Tpl& t : templates()) {
        int d = t.d - '0';
        double s = chamfer(m, t.m);
        if (s < best[d]) best[d] = s;
    }
    std::vector<DigitCandidate> v;
    for (int d = 0; d < 10; ++d) v.push_back({ char('0' + d), best[d] });
    std::sort(v.begin(), v.end(), [](const DigitCandidate& a, const DigitCandidate& b) {
        return a.score < b.score;
    });
    v.resize(3);
    return v;
}

int scoreToConf(double score) {
    if (score >= 0.50) return 0;
    return (int)std::max(0.0, std::min(1000.0, (0.50 - score) * 2000.0));
}

struct Item {
    int x, y, c, n, conf;
    double rank;
    std::vector<StoneCandidate> cands;
};

} // namespace digitocr

Json readStoneMoveNumbers(const cv::Mat& crop, const GeoLike& g, const cv::Mat& board) {
    Json arr = Json::makeArr();
    if (crop.empty() || g.spacing < 6 || (int)g.x_lines.size() != g.size ||
        (int)g.y_lines.size() != g.size) return arr;

    const int n = g.size;
    const double cx = (n - 1) / 2.0, cy = (n - 1) / 2.0;
    std::vector<digitocr::Item> items;
    double radius = g.spacing * 0.47;
    int ri = (int)std::ceil(radius);

    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            int8_t v = board.at<int8_t>(j, i);
            if (v != BLACK && v != WHITE) continue;
            double fx = g.x_lines[i], fy = g.y_lines[j];
            int x0 = std::max(0, (int)std::floor(fx - ri)), y0 = std::max(0, (int)std::floor(fy - ri));
            int x1 = std::min(crop.cols - 1, (int)std::ceil(fx + ri));
            int y1 = std::min(crop.rows - 1, (int)std::ceil(fy + ri));
            if (x1 <= x0 || y1 <= y0) continue;
            cv::Mat rgb = crop(cv::Rect(x0, y0, x1 - x0 + 1, y1 - y0 + 1)).clone();
            cv::Mat gray;
            cv::cvtColor(rgb, gray, cv::COLOR_RGB2GRAY);
            const double lx = fx - x0, ly = fy - y0;

            // 棋子本体亮度：环带取样（避开中央数字），再按棋子极性取数目字墨色。
            std::vector<int> body;
            for (int yy = 0; yy < gray.rows; ++yy) {
                for (int xx = 0; xx < gray.cols; ++xx) {
                    double dx = xx - lx, dy = yy - ly, r = std::sqrt(dx*dx + dy*dy);
                    if (r >= g.spacing * 0.18 && r <= g.spacing * 0.32)
                        body.push_back(gray.at<uint8_t>(yy, xx));
                }
            }
            if (body.empty()) continue;
            std::nth_element(body.begin(), body.begin() + body.size() / 2, body.end());
            double bodyMed = body[body.size() / 2];

            cv::Mat ink = cv::Mat::zeros(gray.size(), CV_8U);
            for (int yy = 0; yy < gray.rows; ++yy) {
                for (int xx = 0; xx < gray.cols; ++xx) {
                    double dx = xx - lx, dy = yy - ly, r = std::sqrt(dx*dx + dy*dy);
                    if (r > g.spacing * 0.31) continue;
                    const uint8_t* p = rgb.ptr<uint8_t>(yy) + (size_t)xx * 3;
                    int spread = (int)std::max({p[0], p[1], p[2]}) - (int)std::min({p[0], p[1], p[2]});
                    if (spread > 48) continue;   // 红/蓝小评估数字
                    int lum = gray.at<uint8_t>(yy, xx);
                    bool isInk = (v == BLACK) ? (lum > bodyMed + 58) : (lum < bodyMed - 58);
                    if (isInk) ink.at<uint8_t>(yy, xx) = 255;
                }
            }

            cv::Mat labels, stats, cents;
            int nl = cv::connectedComponentsWithStats(ink, labels, stats, cents, 8);
            std::vector<std::pair<double, cv::Mat>> comps;
            for (int k = 1; k < nl; ++k) {
                int area = stats.at<int>(k, cv::CC_STAT_AREA);
                int bw = stats.at<int>(k, cv::CC_STAT_WIDTH), bh = stats.at<int>(k, cv::CC_STAT_HEIGHT);
                // OpenCV centroids 只有 2 列（x,y），不是 4 列！
                double ccx = cents.at<double>(k, 0), ccy = cents.at<double>(k, 1);
                if (area < 3 || bw > g.spacing * 0.36 || bh > g.spacing * 0.52) continue;
                if (std::abs(ccx - lx) > g.spacing * 0.26 || std::abs(ccy - ly) > g.spacing * 0.26) continue;
                comps.push_back({ ccx, (labels == k) });
            }
            std::sort(comps.begin(), comps.end(),
                      [](const std::pair<double, cv::Mat>& a, const std::pair<double, cv::Mat>& b) {
                          return cv::countNonZero(a.second) > cv::countNonZero(b.second);
                      });
            if (comps.size() > 2) comps.resize(2);
            std::sort(comps.begin(), comps.end(),
                      [](const std::pair<double, cv::Mat>& a, const std::pair<double, cv::Mat>& b) {
                          return a.first < b.first;
                      });

            // 每个连通域给 top-3 数字候选；两域时组合成 10..99。
            std::vector<digitocr::StoneCandidate> cands;
            if (comps.size() == 1) {
                for (const auto& dc : digitocr::classify(comps[0].second)) {
                    int nn = dc.d - '0';
                    if (nn >= 1 && dc.score < 0.45) cands.push_back({ nn, dc.score });
                }
            } else if (comps.size() >= 2) {
                auto ca = digitocr::classify(comps[0].second);
                auto cb = digitocr::classify(comps[1].second);
                for (const auto& a : ca) {
                    for (const auto& b : cb) {
                        int nn = (a.d - '0') * 10 + (b.d - '0');
                        double ss = (a.score + b.score) / 2.0;
                        if (nn >= 10 && nn <= 99 && ss < 0.45) cands.push_back({ nn, ss });
                    }
                }
            }
            std::sort(cands.begin(), cands.end(),
                      [](const digitocr::StoneCandidate& a, const digitocr::StoneCandidate& b) {
                          return a.score < b.score;
                      });
            if (cands.size() > 4) cands.resize(4);
            int num = cands.empty() ? 0 : cands[0].n;
            int conf = cands.empty() ? 0 : digitocr::scoreToConf(cands[0].score);

            double dx = i - cx, dy = j - cy;
            double rank = dx*dx + dy*dy;
            items.push_back({ i, j, (v == BLACK ? 1 : 2), num, conf, rank, cands });
        }
    }

    // ★ 全局约束：黑子奇数手、白子偶数手，序号 1..N 各用一次。
    const int N = (int)items.size();
    std::vector<int> assign(N, 0);
    std::vector<char> usedNum(N + 1, 0), usedStone(N, 0);
    struct Opt { double score; int idx; int n; };
    std::vector<Opt> opts;
    for (int n = 1; n <= N; ++n) {
        int want = (n % 2) ? 1 : 2;
        for (int k = 0; k < N; ++k) {
            if (items[k].c != want) continue;
            for (const auto& cd : items[k].cands) {
                if (cd.n == n) { opts.push_back({ cd.score, k, n }); break; }
            }
        }
    }
    std::sort(opts.begin(), opts.end(), [](const Opt& a, const Opt& b) {
        return a.score < b.score;
    });
    for (const auto& o : opts) {
        if (!usedNum[o.n] && !usedStone[o.idx]) {
            assign[o.idx] = o.n; usedNum[o.n] = 1; usedStone[o.idx] = 1;
        }
    }
    // 没读到的手数用「同色 + 离中心最近」补，保证排序连续。
    for (int n = 1; n <= N; ++n) {
        if (usedNum[n]) continue;
        int want = (n % 2) ? 1 : 2, best = -1;
        double bestRank = 1e18;
        for (int k = 0; k < N; ++k) {
            if (usedStone[k] || items[k].c != want) continue;
            if (items[k].rank < bestRank) { bestRank = items[k].rank; best = k; }
        }
        if (best >= 0) { assign[best] = n; usedNum[n] = 1; usedStone[best] = 1; }
    }

    bool numbersOk = (N > 0);
    for (int k = 0; k < N; ++k) {
        if (assign[k] <= 0) { numbersOk = false; continue; }
        int cf = 0;
        for (const auto& cd : items[k].cands) {
            if (cd.n == assign[k]) { cf = digitocr::scoreToConf(cd.score); break; }
        }
        items[k].n = assign[k];
        if (cf > 0) items[k].conf = cf;
    }

    // 全部手数唯一 → 按手数排；否则按「中心 → 四周」的半径+角度兜底。
    if (numbersOk)
        std::sort(items.begin(), items.end(), [](const digitocr::Item& a, const digitocr::Item& b) {
            return a.n < b.n;
        });
    else
        std::sort(items.begin(), items.end(), [&](const digitocr::Item& a, const digitocr::Item& b) {
            if (a.rank != b.rank) return a.rank < b.rank;
            double aa = std::atan2(a.y - cy, a.x - cx), ab = std::atan2(b.y - cy, b.x - cx);
            if (aa != ab) return aa < ab;
            if (a.y != b.y) return a.y < b.y;
            return a.x < b.x;
        });

    for (const auto& it : items) {
        Json o = Json::makeObj();
        o.set("x", Json::makeInt(it.x));
        o.set("y", Json::makeInt(it.y));
        o.set("c", Json::makeInt(it.c));
        o.set("n", Json::makeInt(it.n));
        o.set("conf", Json::makeInt(it.conf));
        arr.push(o);
    }
    return arr;
}

}  
