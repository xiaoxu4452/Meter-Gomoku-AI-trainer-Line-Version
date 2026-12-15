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
#include <cstring>
#include <cwchar>
#include <functional>
#include <map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "gbcnn.h"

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

// Grid-line occlusion reader (fourth classifier, targets white-on-light and
// same-colour boards). Absolute brightness and local contrast both fail when a
// white stone sits on a light board because the stone and background have
// nearly identical luminance (measured 234 vs 235). However, stones cover the
// cross grid lines regardless of colour:
//   empty cell: x/y arms sample the lines (dark), diagonals sample background
//               (bright), so diag-arm is large (measured 65+);
//   occupied cell: both arms and diagonals hit the stone, so diag-arm ~ 0
//               (measured -2..-9, same for black and white).
// Once occupancy is detected, classify colour by the luminance difference
// between the stone interior and the four cell corners (clearly darker ->
// black, otherwise white). Works only when lines are visible: first check the
// board-wide high quantile of diag-arm and give up if most cells show no line.
void readStonesOcclusion(const cv::Mat& crop, const GeoLike& g, cv::Mat& board,
                         Json& diag, const SyncRecogParams& p) {
    const int n = g.size;
    board = cv::Mat(n, n, CV_8SC1, cv::Scalar(0));
    diag = Json::makeObj();
    diag.set("reader", Json::makeStr("occl"));
    if (crop.empty() || crop.type() != CV_8UC3 || n < 2 || g.spacing < 6.0 ||
        (int)g.x_lines.size() != n || (int)g.y_lines.size() != n) {
        diag.set("occl", Json::makeStr("bad-geometry"));
        return;
    }
    const int H = crop.rows, W = crop.cols;
    constexpr double kPi = 3.14159265358979323846;
    cv::Mat gray;
    cv::cvtColor(crop, gray, cv::COLOR_RGB2GRAY);

    auto lumAt = [&](double x, double y) -> int {
        const int xi = (int)std::lround(x), yi = (int)std::lround(y);
        if (xi < 0 || yi < 0 || xi >= W || yi >= H) return -1;
        return (int)gray.at<uint8_t>(yi, xi);
    };
    auto medianOf = [](std::vector<int>& v) {
        if (v.empty()) return 0;
        const size_t k = v.size() / 2;
        std::nth_element(v.begin(), v.begin() + (long)k, v.end());
        return v[k];
    };

    const double sp = g.spacing;
    const double armR0 = 0.16 * sp, armR1 = 0.42 * sp;
    const double lineThr = 22.0;                 // diag-arm 超过它 ⇒ 线可见 ⇒ 空格
    std::vector<int> armV, diagV, innerV, cornerV;
    armV.reserve(64); diagV.reserve(64); innerV.reserve(64); cornerV.reserve(64);

    int lineVisible = 0, stones = 0;
    std::vector<int> lineGaps;                   // 全盘 (diag-arm) 分布，用于校验收敛
    lineGaps.reserve((size_t)n * n);

    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const double cx = g.x_lines[i], cy = g.y_lines[j];
            armV.clear(); diagV.clear(); innerV.clear(); cornerV.clear();
            for (int k = 0; k < 10; ++k) {
                const double r = armR0 + (armR1 - armR0) * k / 9.0;
                for (int a = 0; a < 4; ++a) {
                    const double ang = a * kPi / 2.0;
                    const int v = lumAt(cx + r * std::cos(ang), cy + r * std::sin(ang));
                    if (v >= 0) armV.push_back(v);
                    const double ang2 = ang + kPi / 4.0;
                    const int v2 = lumAt(cx + r * std::cos(ang2), cy + r * std::sin(ang2));
                    if (v2 >= 0) diagV.push_back(v2);
                }
            }
            if (armV.empty() || diagV.empty()) continue;
            const int arm = medianOf(armV), diagVmed = medianOf(diagV);
            const int gap = diagVmed - arm;
            lineGaps.push_back(gap);
            if (gap > lineThr) { ++lineVisible; continue; }   // 线还看得见 ⇒ 空格

            // 棋子内部：0.20~0.34 格距、避开十字臂（π/8 偏移）
            for (int k = 0; k < 5; ++k) {
                const double r = (0.20 + 0.035 * k) * sp;
                for (int a = 0; a < 8; ++a) {
                    const double ang = kPi / 8.0 + a * kPi / 4.0;
                    const int v = lumAt(cx + r * std::cos(ang), cy + r * std::sin(ang));
                    if (v >= 0) innerV.push_back(v);
                }
            }
            // 真正的底色：格子四角（对角 ±0.48 格距）附近的小块
            for (int sxs = -1; sxs <= 1; sxs += 2) {
                for (int sys = -1; sys <= 1; sys += 2) {
                    const double ang = std::atan2((double)sys, (double)sxs);
                    for (int d = -1; d <= 1; ++d) {
                        const double r = 0.48 * sp + 0.05 * sp * d;
                        const int v = lumAt(cx + r * std::cos(ang), cy + r * std::sin(ang));
                        if (v >= 0) cornerV.push_back(v);
                    }
                }
            }
            if (innerV.empty() || cornerV.empty()) continue;
            const int inner = medianOf(innerV), back = medianOf(cornerV);
            board.at<int8_t>(j, i) = (inner < back - 26) ? (int8_t)BLACK : (int8_t)WHITE;
            ++stones;
        }
    }

    // 「线可见」证据必须足够多，否则这套判别不成立（无网格/线极淡的主题）。
    int p75 = 0;
    if (!lineGaps.empty()) {
        const size_t k = (size_t)(lineGaps.size() * 3 / 4);
        std::nth_element(lineGaps.begin(), lineGaps.begin() + (long)k, lineGaps.end());
        p75 = lineGaps[k];
    }
    const bool usable = (p75 >= 30) && ((double)lineVisible >= 0.10 * (double)(n * n));
    diag.set("occl", Json::makeBool(usable));
    diag.set("occl_line_p75", Json::makeInt(p75));
    diag.set("occl_line_visible", Json::makeInt(lineVisible));
    diag.set("occl_stones", Json::makeInt(stones));
    if (!usable) board.setTo(0);
    (void)p;
}

// ---------------------------------------------------------- Adaptive stone reader (experimental)
// The original five thresholds are absolute: in dark green or coloured themes
// every pixel can satisfy the three-channel <= blackOffset test, marking every
// cell black (measured 7BC5: 94 black, 0 white). Use two relative criteria:
//   (1) Occupancy: grid lines are visible at empty intersections and disappear
//       under a stone, so |arm - diag| drops sharply. Take absolute values
//       (dark boards invert the sign) with threshold = 0.5 * board median.
//   (2) Colour: the luminance difference dc between the stone centre and the
//       four corner backgrounds is bimodal; 2-means splits it adaptively without
//       whiteOffset/blackOffset.
namespace {
constexpr double kPiA = 3.14159265358979323846;
struct CellF { double bg = 128, cen = 128, arm = 128, dg = 128, fill = 0, ink = 0; };

double medianD(std::vector<double>& v) {
    if (v.empty()) return 0.0;
    const size_t k = v.size() / 2;
    std::nth_element(v.begin(), v.begin() + (long)k, v.end());
    return v[k];
}

void cellFeatAt(const cv::Mat& rgb, double cx, double cy, double p, CellF& f) {
    const int H = rgb.rows, W = rgb.cols;
    auto lum = [&](int x, int y) {
        const uint8_t* q = rgb.ptr<uint8_t>(y);
        return 0.299 * q[x * 3] + 0.587 * q[x * 3 + 1] + 0.114 * q[x * 3 + 2];
    };
    std::vector<double> cm;
    const double off = 0.40 * p, hr = std::max(1.0, 0.10 * p);
    for (int sx = -1; sx <= 1; sx += 2) {
        for (int sy = -1; sy <= 1; sy += 2) {
            const double bx = cx + sx * off, by = cy + sy * off;
            std::vector<double> vals;
            for (int y = (int)std::floor(by - hr); y <= (int)std::ceil(by + hr); ++y) {
                if (y < 0 || y >= H) continue;
                for (int x = (int)std::floor(bx - hr); x <= (int)std::ceil(bx + hr); ++x) {
                    if (x < 0 || x >= W) continue;
                    vals.push_back(lum(x, y));
                }
            }
            if (!vals.empty()) cm.push_back(medianD(vals));
        }
    }
    f.bg = cm.empty() ? 128.0 : medianD(cm);

    const double hc = std::max(1.0, 0.25 * p);
    std::vector<double> cv2;
    for (int y = (int)std::floor(cy - hc); y <= (int)std::ceil(cy + hc); ++y) {
        if (y < 0 || y >= H) continue;
        for (int x = (int)std::floor(cx - hc); x <= (int)std::ceil(cx + hc); ++x) {
            if (x < 0 || x >= W) continue;
            cv2.push_back(lum(x, y));
        }
    }
    f.cen = cv2.empty() ? f.bg : medianD(cv2);

    std::vector<double> av, dv;
    for (int k = 0; k < 8; ++k) {
        const double r = (0.14 + 0.30 * k / 7.0) * p;
        for (int a = 0; a < 4; ++a) {
            const double ang = a * kPiA / 2.0;
            const int x = (int)std::lround(cx + r * std::cos(ang));
            const int y = (int)std::lround(cy + r * std::sin(ang));
            if (x >= 0 && y >= 0 && x < W && y < H) av.push_back(lum(x, y));
            const double ang2 = ang + kPiA / 4.0;
            const int x2 = (int)std::lround(cx + r * std::cos(ang2));
            const int y2 = (int)std::lround(cy + r * std::sin(ang2));
            if (x2 >= 0 && y2 >= 0 && x2 < W && y2 < H) dv.push_back(lum(x2, y2));
        }
    }
    f.arm = av.empty() ? f.bg : medianD(av);
    f.dg = dv.empty() ? f.bg : medianD(dv);

    // 填充率 / 稀疏笔画率：棋子是一整片圆盘（±25 亮差覆盖 ~70% 面积），
    // 而坐标字母、评估数字只是稀疏笔画（~10~20%）。用来把「压着字的空点」摘掉。
    const double hf = std::max(1.0, 0.34 * p);
    int nFill = 0, nTot = 0;
    std::vector<double> diff;
    for (int y = (int)std::floor(cy - hf); y <= (int)std::ceil(cy + hf); ++y) {
        if (y < 0 || y >= H) continue;
        for (int x = (int)std::floor(cx - hf); x <= (int)std::ceil(cx + hf); ++x) {
            if (x < 0 || x >= W) continue;
            const double v = lum(x, y);
            diff.push_back(std::fabs(v - f.bg));
            ++nTot;
            if (std::fabs(v - f.bg) > 25.0) ++nFill;
        }
    }
    f.fill = nTot ? (double)nFill / nTot : 0.0;
    f.ink = diff.empty() ? 0.0 : medianD(diff);
}
} // namespace

void readStonesAdaptive(const cv::Mat& crop, const GeoLike& g, cv::Mat& board, Json& diag) {
    const int n = g.size;
    board.create(n, n, CV_8S);
    board.setTo(0);
    if (crop.empty() || n < 2) return;

    const double p = g.spacing;
    std::vector<CellF> F((size_t)n * n);
    std::vector<double> occ, dcAll;
    occ.reserve((size_t)n * n);
    dcAll.reserve((size_t)n * n);
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            CellF& f = F[(size_t)j * n + i];
            cellFeatAt(crop, g.x_lines[i], g.y_lines[j], p, f);
            occ.push_back(std::fabs(f.arm - f.dg));
            dcAll.push_back(f.cen - f.bg);
        }
    }
    std::vector<double> occSorted = occ, dcSorted = dcAll;
    std::sort(occSorted.begin(), occSorted.end());
    std::sort(dcSorted.begin(), dcSorted.end());
    const double lc = occSorted[occSorted.size() / 2];              // 全盘线对比中位数
    const double q1 = dcSorted[dcSorted.size() / 4];
    const double q3 = dcSorted[dcSorted.size() * 3 / 4];
    const double sig = std::max(3.0, (q3 - q1) / 1.349);            // 空格 dc 的稳健尺度

    // ---- ① 有无棋子 ----
    //   注意**不能**只用一个「|dc| 阈值」：同一张图上黑子可以是 -155 而白子只有 +35
    //   （A10DC：浅木底 200、黑子 45、白子 235），单一阈值必然把一侧整批丢掉。
    //   所以两侧各自用同一个「稳健尺度」门槛，真正的判别主力交给填充率：
    //   棋子 = 整片圆盘（fill≈0.94），压着字的空点 = 稀疏笔画（≈0.63），空点≈0。
    const double dcGate = std::max(10.0, 3.0 * sig);
    const bool lineUsable = lc >= 22.0;                              // 线不清楚时别信遮挡

    std::vector<int> isStone((size_t)n * n, 0);
    std::vector<double> stoneDc;
    for (int k = 0; k < n * n; ++k) {
        bool s = (std::fabs(dcAll[k]) > dcGate) && (F[k].fill >= 0.80);  // 圆盘 + 有色差
        if (!s && lineUsable && occ[k] < lc * 0.5) s = true;         // 线被压住（同色盘兜底）
        if (s) { isStone[k] = 1; stoneDc.push_back(dcAll[k]); }
    }

    // 棋子内部色差的 2-means 分界（黑白）
    double thr = 0.0;
    double sep = 0.0;
    if (stoneDc.size() >= 4) {
        std::vector<double> tmp = stoneDc;
        std::sort(tmp.begin(), tmp.end());
        double c0 = tmp.front(), c1 = tmp.back();
        for (int it = 0; it < 12; ++it) {
            double s0 = 0, s1 = 0;
            int n0 = 0, n1 = 0;
            for (double v : stoneDc) {
                if (std::fabs(v - c0) <= std::fabs(v - c1)) { s0 += v; ++n0; }
                else { s1 += v; ++n1; }
            }
            if (n0 > 0) c0 = s0 / n0;
            if (n1 > 0) c1 = s1 / n1;
        }
        sep = std::fabs(c1 - c0);
        thr = (c0 + c1) * 0.5;
        if (sep < std::max(10.0, 3.0 * sig)) thr = 0.0;              // 只有一种颜色
    }

    int nb = 0, nw = 0;
    for (int j = 0; j < n; ++j) {
        for (int i = 0; i < n; ++i) {
            const int k = j * n + i;
            if (!isStone[k]) continue;
            if (dcAll[k] < thr) { board.at<int8_t>(j, i) = (int8_t)BLACK; ++nb; }
            else { board.at<int8_t>(j, i) = (int8_t)WHITE; ++nw; }
        }
    }

    diag.set("adapt_lc", Json::makeInt((long long)std::lround(lc)));
    diag.set("adapt_sig", Json::makeInt((long long)std::lround(sig)));
    diag.set("adapt_thr", Json::makeInt((long long)std::lround(thr)));
    diag.set("adapt_sep", Json::makeInt((long long)std::lround(sep)));
    diag.set("adapt_gate", Json::makeStr(lineUsable ? "dc+line" : "dc"));

    if (const char* fp = getenv("GB_VISION_DUMP_FEAT")) {
        if (FILE* f = fopen(fp, "w")) {
            fprintf(f, "j,i,bg,cen,arm,dg,occ,dc,fill,ink,stone\n");
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i) {
                    const CellF& f2 = F[(size_t)j * n + i];
                    fprintf(f, "%d,%d,%.1f,%.1f,%.1f,%.1f,%.1f,%.1f,%.3f,%.1f,%d\n",
                            j, i, f2.bg, f2.cen, f2.arm, f2.dg,
                            std::fabs(f2.arm - f2.dg), f2.cen - f2.bg,
                            f2.fill, f2.ink, isStone[(size_t)j * n + i]);
                }
            fclose(f);
        }
    }
}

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

    // Use a common cell spacing for both axes: on an axis-aligned square board,
    // vertical and horizontal spacing should be equal. HoughLinesP estimated each
    // axis independently with +/-1..3 px error, giving boardPixelW != boardPixelH
    // and a non-square outline. Average the two spacings (rounded) so grid lines
    // are equally spaced and the outer frame is square.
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

    // The JSON value defaults to null and set() cannot write into null; convert diag
    // to an object first. Without this, every sync diagnostic (sync/suspect/
    // read_ms/cells) was dropped and the host saw "diag": null, mistaking sync for
    // the adaptive reader and never seeing suspect=true.
    diag = Json::makeObj();

    // Per-cell statistics for the loosened-threshold re-read (kept only when allowRelax, zero cost otherwise)
    std::vector<SyncCell> stats;
    if (allowRelax) stats.assign((size_t)n * n, SyncCell());

    // Debug: GB_VISION_DUMP_CELLS=<csv> dumps per-cell black/white ratios and
    // trueWhite to diagnose whether white stones fail the ratio or trueWhite gate.
    const char* dumpCellsPath = getenv("GB_VISION_DUMP_CELLS");
    std::vector<SyncCell> allStats;
    if (dumpCellsPath) allStats.assign((size_t)n * n, SyncCell());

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
                if (dumpCellsPath) allStats[idx] = c;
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

    // Loosened-threshold re-read when a whole board yields zero stones. In many
    // screenshots the stone diameter is only ~0.3 of the cell spacing, so the
    // occupied fraction pi/4*(2r/spacing)^2 is ~28% < the default 33%, and all 225
    // cells are classified EMPTY: Hough still finds the board geometry but every
    // stone is lost. Offline reproduction: a synthetic board with r=0.30*spacing
    // gives B=0/W=0 with defaults, and B=5/W=5 once the ratio drops to 18.
    // Trigger only when all 225 cells were freshly read as empty: use a temporary
    // threshold of 0.6 * this frame's peak, requiring peak >= 10% and at least +8%
    // above the median so empty boards, star points and grid lines do not produce
    // false stones. Steady-state link recognition (allowRelax=false) is unchanged.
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
            if (r >= userPct) return false;                 // not looser than the user threshold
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

    if (dumpCellsPath) {
        FILE* fp = fopen(dumpCellsPath, "w");
        if (fp) {
            fprintf(fp, "i,j,bp,wp,pure,almost,trueWhite,cls\n");
            for (int j = 0; j < n; ++j) {
                for (int i = 0; i < n; ++i) {
                    const size_t idx = (size_t)j * n + i;
                    const SyncCell& c = allStats[idx];
                    fprintf(fp, "%d,%d,%d,%d,%d,%d,%d,%d\n", i, j, c.blackPercent, c.whitePercent,
                            c.pureWhitePercent, c.almostWhitePercent, c.trueWhite ? 1 : 0,
                            (int)board.at<int8_t>(j, i));
                }
            }
            fclose(fp);
        }
    }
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

// ========================================================== Move-number OCR
//
// Sample screenshots print move numbers 1..53 on stones along with small red/
// blue evaluation digits. Accept only centred, grayscale, relatively large
// digits: coloured digits fail the neutrality gate and wood grain/grid lines
// are excluded by the stone-body relative threshold. Glyph templates for 0-9
// (Arial, Segoe UI, Microsoft YaHei, SimSun, Times, Calibri; regular and bold;
// 10..40 px) are rendered at runtime with Windows GDI and compared by Chamfer
// distance, which tolerates antialiasing and stroke-width variation better than
// IoU, without external OCR dependencies.
namespace digitocr {

// 模板只留「笔画像素下标 + 到最近笔画的距离场」：Chamfer 只需要这两样，
// 原始 24x24 掩膜留着既占内存又逼着每次比较重算 distanceTransform。
struct Tpl { char d; std::vector<int> ink; std::vector<float> dt; double asp = 1.0; };
struct DigitCandidate { char d; double score; };
struct StoneCandidate { int n; double score; };

// 模板表要渲 3000+ 个字形，CreateCompatibleDC / CreateDIBSection / CreateFont
// 每次都重建会白吃掉几百毫秒 —— 这里常驻一份 DC + 位图 + 字体缓存。
struct GdiCtx {
    HDC dc = nullptr;
    HBITMAP hb = nullptr;
    void* bits = nullptr;
    HGDIOBJ oldBmp = nullptr;
    std::map<std::pair<std::wstring, int>, HFONT> fonts;
    bool ok = false;

    GdiCtx() {
        dc = CreateCompatibleDC(nullptr);
        if (!dc) return;
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 64;
        bi.bmiHeader.biHeight = -64;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 24;
        bi.bmiHeader.biCompression = BI_RGB;
        hb = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!hb) { DeleteDC(dc); dc = nullptr; return; }
        oldBmp = SelectObject(dc, hb);
        ok = true;
    }
    ~GdiCtx() {
        for (auto& kv : fonts) DeleteObject(kv.second);
        if (dc) {
            if (oldBmp) SelectObject(dc, oldBmp);
            if (hb) DeleteObject(hb);
            DeleteDC(dc);
        }
    }
    HFONT font(const std::wstring& face, int weight, int px) {
        const std::pair<std::wstring, int> key(face, weight * 1000 + px);
        auto it = fonts.find(key);
        if (it != fonts.end()) return it->second;
        HFONT f = CreateFontW(px, 0, 0, 0, weight, 0, 0, 0,
                              DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                              ANTIALIASED_QUALITY, DEFAULT_PITCH, face.c_str());
        fonts[key] = f;
        return f;
    }
};

GdiCtx& gdi() { static GdiCtx c; return c; }

cv::Mat renderGlyph(wchar_t ch, const wchar_t* face, int weight, int px) {
    const int W = 64, H = 64;
    GdiCtx& c = gdi();
    if (!c.ok) return cv::Mat();
    std::memset(c.bits, 0, (size_t)W * H * 3);
    HGDIOBJ oldFont = SelectObject(c.dc, c.font(face, weight, px));
    SetBkColor(c.dc, RGB(0, 0, 0));
    SetTextColor(c.dc, RGB(255, 255, 255));
    RECT rc{ 0, 0, W, H };
    DrawTextW(c.dc, &ch, 1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(c.dc, oldFont);
    cv::Mat img(H, W, CV_8UC3, c.bits);
    cv::Mat gray;
    cv::cvtColor(img, gray, cv::COLOR_BGR2GRAY);
    return gray.clone();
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

// 把 24x24 的 0/255 掩膜压成 Chamfer 需要的两样东西：笔画像素下标 + 距离场。
void buildTpl(char d, const cv::Mat& m, std::vector<Tpl>& out) {
    Tpl t;
    t.d = d;
    t.ink.reserve(128);
    for (int y = 0; y < 24; ++y)
        for (int x = 0; x < 24; ++x)
            if (m.at<uint8_t>(y, x)) t.ink.push_back(y * 24 + x);
    if (t.ink.empty()) return;
    {   // 宽高比（照「截图同步工具」的模板先验：1 与 8/0 靠它才分得开）
        int minx = 24, maxx = -1, miny = 24, maxy = -1;
        for (int k : t.ink) {
            const int y = k / 24, x = k % 24;
            minx = std::min(minx, x); maxx = std::max(maxx, x);
            miny = std::min(miny, y); maxy = std::max(maxy, y);
        }
        if (maxx >= minx && maxy >= miny)
            t.asp = (double)(maxx - minx + 1) / (double)(maxy - miny + 1);
    }
    cv::Mat inv(24, 24, CV_8U, cv::Scalar(1));
    for (int k : t.ink) inv.at<uint8_t>(k / 24, k % 24) = 0;
    cv::Mat dt;
    cv::distanceTransform(inv, dt, cv::DIST_L2, 3);
    t.dt.assign(576, 0.f);
    const float* p = dt.ptr<float>(0);
    std::copy(p, p + 576, t.dt.begin());
    out.push_back(std::move(t));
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
    // 归一化后 10..40px 里大量字号落到同一个 24x24 掩膜（先缩到长边 20 再二值化），
    // 逐条 Chamfer 毫无意义 —— 这里用掩膜指纹去重，比较次数直接从 3720 掉到几百。
    std::unordered_set<uint64_t> seen;
    std::vector<Tpl> out;
    for (const wchar_t* face : faces) {
        for (int weight : { FW_NORMAL, FW_BOLD }) {
            for (int px = 10; px <= 40; ++px) {
                for (char d = '0'; d <= '9'; ++d) {
                    cv::Mat m = normalizeMask(renderGlyph((wchar_t)d, face, weight, px));
                    if (m.empty()) continue;
                    uint64_t h = 1469598103934665603ULL;
                    for (int k = 0; k < 576; ++k) {
                        h ^= m.at<uint8_t>(k / 24, k % 24);
                        h *= 1099511628211ULL;
                    }
                    h = h * 31u + (uint64_t)(d - '0');
                    if (!seen.insert(h).second) continue;
                    buildTpl(d, m, out);
                }
            }
        }
    }
    t.swap(out);
    return t;
}

// 待分类字形：只算一次距离场，随后与整张模板表比对只用查表。
struct Query {
    std::vector<int> ink;
    std::vector<float> dt;
    double asp = 1.0;
    explicit Query(const cv::Mat& m) {
        ink.reserve(128);
        for (int y = 0; y < 24; ++y)
            for (int x = 0; x < 24; ++x)
                if (m.at<uint8_t>(y, x)) ink.push_back(y * 24 + x);
        if (ink.empty()) return;
        {
            int minx = 24, maxx = -1, miny = 24, maxy = -1;
            for (int k : ink) {
                const int y = k / 24, x = k % 24;
                minx = std::min(minx, x); maxx = std::max(maxx, x);
                miny = std::min(miny, y); maxy = std::max(maxy, y);
            }
            if (maxx >= minx && maxy >= miny)
                asp = (double)(maxx - minx + 1) / (double)(maxy - miny + 1);
        }
        cv::Mat inv(24, 24, CV_8U, cv::Scalar(1));
        for (int k : ink) inv.at<uint8_t>(k / 24, k % 24) = 0;
        cv::Mat d;
        cv::distanceTransform(inv, d, cv::DIST_L2, 3);
        dt.assign(576, 0.f);
        const float* p = d.ptr<float>(0);
        std::copy(p, p + 576, dt.begin());
    }
    // Bidirectional Chamfer distance: glyph strokes to template strokes plus
    // template strokes to glyph strokes, normalised by total stroke count.
    // Add an aspect-ratio prior (log difference * 0.085) because Chamfer alone
    // cannot separate shapes such as 1/7, 6/8 or 0/9 that have similar stroke
    // counts but different width/height ratios; log ratio is scale invariant.
    double vs(const Tpl& t) const {
        if (ink.empty() || t.ink.empty() || dt.empty()) return 9.0;
        double sum = 0.0;
        for (int k : ink) sum += (double)t.dt[k];
        for (int k : t.ink) sum += (double)dt[k];
        const int cnt = (int)(ink.size() + t.ink.size());
        const double base = cnt ? sum / (double)cnt : 9.0;
        const double ar = std::fabs(std::log(std::max(1e-3, asp) / std::max(1e-3, t.asp)));
        return base + 0.085 * ar;
    }
};

// Build the exact tensor the glyph CNN was trained on: bbox crop, min-max
// normalise, aspect-preserving resize so the long side is 18, centre in 24x24,
// ink always bright. Keep this in sync with train/synth.py:extract_glyph().
cv::Mat cnnInput(const cv::Mat& gray, const cv::Rect& bb, bool inkBright) {
    if (gray.empty() || bb.width < 2 || bb.height < 2) return cv::Mat();
    cv::Rect r(bb.x - 1, bb.y - 1, bb.width + 2, bb.height + 2);
    r &= cv::Rect(0, 0, gray.cols, gray.rows);
    if (r.width < 2 || r.height < 2) return cv::Mat();
    cv::Mat g = gray(r).clone();
    double lo = 0, hi = 0;
    cv::minMaxLoc(g, &lo, &hi);
    if (hi - lo < 6) return cv::Mat();
    g.convertTo(g, CV_32F);
    g = (g - (float)lo) * (1.0f / (float)(hi - lo));
    if (!inkBright) g = 1.0f - g;
    const double sc = 18.0 / std::max(g.cols, g.rows);
    cv::resize(g, g, cv::Size(std::max(1, (int)std::lround(g.cols * sc)),
                             std::max(1, (int)std::lround(g.rows * sc))),
               0, 0, sc < 1.0 ? cv::INTER_AREA : cv::INTER_LINEAR);
    cv::Mat out = cv::Mat::zeros(24, 24, CV_32F);
    const int ox = (24 - g.cols) / 2, oy = (24 - g.rows) / 2;
    g.copyTo(out(cv::Rect(ox, oy, g.cols, g.rows)));
    cv::Mat blur;
    cv::GaussianBlur(out, blur, cv::Size(0, 0), 1.2);
    out = out * 0.85f + blur * 0.15f;
    return out;
}

// Per-glyph candidates: CNN probabilities first (the global solver can repair a
// wrong argmax if the right digit is still on the list), Chamfer merged in when the
// CNN is not sure - it is very strong on crisp screenshots, which is the main input.
std::vector<DigitCandidate> classify(const cv::Mat& component, const cv::Mat& g24) {
    std::vector<DigitCandidate> v;
    bool sure = false;
    if (!g24.empty() && g24.type() == CV_32FC1) {
        float p[11];
        gb::cnn::digitProbs(g24, p);
        for (int d = 0; d < 10; ++d)
            if (p[d] >= 0.02f) v.push_back({ (char)('0' + d), (double)(1.0f - p[d]) });
        std::sort(v.begin(), v.end(), [](const DigitCandidate& a, const DigitCandidate& b) {
            return a.score < b.score;
        });
        if (v.size() > 6) v.resize(6);
        sure = !v.empty() && v[0].score <= 0.35;   // >= 65% probability
    }
    if (sure) return v;

    cv::Mat m = normalizeMask(component);
    if (m.empty()) return v;
    Query q(m);
    double best[10];
    for (int d = 0; d < 10; ++d) best[d] = 9.0;
    // Chamfer pruning (speed only, same criterion): evaluating 7340 templates with
    // full bidirectional Chamfer is expensive. Use two cheap font/size-robust
    // features (aspect ratio and stroke density) to keep the nearest 12 templates
    // per class, then compare exactly (7340 -> 120, about 60x). Log ratio is
    // precomputed in the index, leaving two fabs calls per query. Keeping 12 rather
    // than 1 avoids pruning the true match when font density varies by nearly 2x;
    // this is the only point that can change the result set, so it is conservative.
    struct Prune {
        std::vector<std::vector<int>> byDigit;
        std::vector<double> logAsp, logMass;
    };
    static const Prune& pr = []() -> const Prune& {
        static Prune p;
        if (!p.byDigit.empty()) return p;
        p.byDigit.assign(10, {});
        const auto& ts = templates();
        p.logAsp.resize(ts.size());
        p.logMass.resize(ts.size());
        for (size_t k = 0; k < ts.size(); ++k) {
            p.logAsp[k] = std::log(std::max(1e-3, ts[k].asp));
            p.logMass[k] = std::log(std::max(1e-3, (double)ts[k].ink.size() / 576.0));
            p.byDigit[ts[k].d - '0'].push_back((int)k);
        }
        return p;
    }();
    const double qa = std::log(std::max(1e-3, q.asp));
    const double qm = std::log(std::max(1e-3, (double)q.ink.size() / 576.0));
    const auto& ts = templates();
    std::vector<std::pair<double, int>> rank;
    for (int d = 0; d < 10; ++d) {
        const auto& ids = pr.byDigit[d];
        rank.clear();
        rank.reserve(ids.size());
        for (int k : ids)
            rank.emplace_back(std::fabs(pr.logAsp[k] - qa) + 0.6 * std::fabs(pr.logMass[k] - qm), k);
        const size_t keep = std::min<size_t>(12, rank.size());
        std::partial_sort(rank.begin(), rank.begin() + keep, rank.end());
        for (size_t t = 0; t < keep; ++t) {
            const double sc = q.vs(ts[rank[t].second]);
            if (sc < best[d]) best[d] = sc;
        }
    }
    // Keep every digit with a plausible template match: the cheapest-per-stone
    // choice is not the answer, the cheapest *complete 1..N assignment* is.
    std::vector<DigitCandidate> cv2;
    for (int d = 0; d < 10; ++d)
        if (best[d] < 0.62) cv2.push_back({ (char)('0' + d), best[d] });
    std::sort(cv2.begin(), cv2.end(), [](const DigitCandidate& a, const DigitCandidate& b) {
        return a.score < b.score;
    });
    if (cv2.size() > 4) cv2.resize(4);
    for (const auto& c : cv2) {
        bool dup = false;
        for (const auto& e : v) if (e.d == c.d) { dup = true; break; }
        if (!dup) v.push_back(c);
    }
    std::sort(v.begin(), v.end(), [](const DigitCandidate& a, const DigitCandidate& b) {
        return a.score < b.score;
    });
    if (v.size() > 6) v.resize(6);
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
    bool ink = false;          // 这颗子上真的找到笔画（= 印了手数）
};

} // namespace digitocr

namespace {

// Minimum-cost assignment (Kuhn-Munkres with potentials), n <= 225 so O(n^3) is
// ~11M operations - cheaper than one board paint. The old greedy pass locked in
// every early high-confidence guess and then could not repair a single mistake,
// which is exactly how a 1-off digit broke the whole 1..N sequence.
std::vector<int> hungarian(const std::vector<std::vector<double>>& a) {
    const int n = (int)a.size();
    const double INF = 1e18;
    std::vector<double> u(n + 1, 0.0), v(n + 1, 0.0);
    std::vector<int> p(n + 1, 0), way(n + 1, 0);
    for (int i = 1; i <= n; ++i) {
        p[0] = i;
        int j0 = 0;
        std::vector<double> minv(n + 1, INF);
        std::vector<char> used(n + 1, 0);
        do {
            used[j0] = 1;
            const int i0 = p[j0];
            int j1 = -1;
            double delta = INF;
            for (int j = 1; j <= n; ++j) {
                if (used[j]) continue;
                const double cur = a[i0 - 1][j - 1] - u[i0] - v[j];
                if (cur < minv[j]) { minv[j] = cur; way[j] = j0; }
                if (minv[j] < delta) { delta = minv[j]; j1 = j; }
            }
            if (j1 < 0) break;
            for (int j = 0; j <= n; ++j) {
                if (used[j]) { u[p[j]] += delta; v[j] -= delta; }
                else minv[j] -= delta;
            }
            j0 = j1;
        } while (p[j0] != 0);
        do {
            const int j1 = way[j0];
            p[j0] = p[j1];
            j0 = j1;
        } while (j0);
    }
    std::vector<int> ans(n, -1);
    for (int j = 1; j <= n; ++j)
        if (p[j] > 0 && p[j] <= n) ans[p[j] - 1] = j - 1;
    return ans;
}

}  // namespace

Json readStoneMoveNumbers(const cv::Mat& crop, const GeoLike& g, cv::Mat& board, bool strict) {
    Json arr = Json::makeArr();
    const bool dperf = getenv("GB_VISION_PERF") != nullptr;
    const long long dt0 = (long long)(cv::getTickCount() * 1000 / cv::getTickFrequency());
    if (crop.empty() || g.spacing < 6 || (int)g.x_lines.size() != g.size ||
        (int)g.y_lines.size() != g.size) return arr;

    const int n = g.size;
    const double cx = (n - 1) / 2.0, cy = (n - 1) / 2.0;
    std::vector<digitocr::Item> items;
    int nComps = 0, nCands = 0;          // 有笔画的棋子数 / 有数字候选的棋子数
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
            const double r0sq = g.spacing * 0.33 * g.spacing * 0.33, r1sq = g.spacing * 0.42 * g.spacing * 0.42;
            for (int yy = 0; yy < gray.rows; ++yy) {
                for (int xx = 0; xx < gray.cols; ++xx) {
                    const double dx = xx - lx, dy = yy - ly, d2 = dx * dx + dy * dy;
                    // The sampling ring lies between the digit and the stone edge: 0.18..0.32 of
                    // the cell spacing overlapped two-digit strokes, pulling bodyMed down and
                    // biasing the +/-58 threshold. Compare squared distances to avoid one sqrt per
                    // pixel (mathematically equivalent).
                    if (d2 >= r0sq && d2 <= r1sq)
                        body.push_back(gray.at<uint8_t>(yy, xx));
                }
            }
            if (body.empty()) continue;
            std::nth_element(body.begin(), body.begin() + body.size() / 2, body.end());
            double bodyMed = body[body.size() / 2];

            // Otsu over the disc gives the ink/body split; clamp it with the body
            // median so a low-contrast crop cannot turn the stone itself into ink.
            int inkThr = 0;
            {
                int hist[256] = { 0 };
                long total = 0, sum = 0;
                for (int yy = 0; yy < gray.rows; ++yy) {
                    for (int xx = 0; xx < gray.cols; ++xx) {
                        double ddx = xx - lx, ddy = yy - ly;
                        if (ddx * ddx + ddy * ddy > (g.spacing * 0.31) * (g.spacing * 0.31)) continue;
                        int lv = gray.at<uint8_t>(yy, xx);
                        ++hist[lv]; ++total; sum += lv;
                    }
                }
                double bestVar = -1.0, mu0 = 0.0, mu1 = 0.0;
                long w0 = 0; long s0 = 0;
                for (int t = 0; t < 256; ++t) {
                    if (!hist[t]) continue;
                    w0 += hist[t]; s0 += (long)hist[t] * t;
                    long w1 = total - w0;
                    if (!w1) break;
                    double m0 = (double)s0 / w0, m1 = (double)(sum - s0) / w1;
                    double var = (double)w0 * w1 * (m0 - m1) * (m0 - m1);
                    if (var > bestVar) { bestVar = var; mu0 = m0; mu1 = m1; inkThr = t; }
                }
                int m = (int)std::lround(std::max(10.0, std::min(46.0, std::abs(mu1 - mu0) * 0.35)));
                if (v == BLACK) inkThr = (int)std::max<double>(inkThr, bodyMed + m);
                else            inkThr = (int)std::min<double>(inkThr, bodyMed - m);
                inkThr = std::max(1, std::min(254, inkThr));
            }

            // Two ink thresholds. The fixed +-58 that shipped for years is still the
            // best judge on crisp screenshots; Otsu is only tried when it finds no
            // glyph at all, which is the photo case (compressed body/ink gap).
            cv::Mat ink = cv::Mat::zeros(gray.size(), CV_8U);
            auto buildInk = [&](int thr) {
                ink.setTo(0);
                for (int yy = 0; yy < gray.rows; ++yy) {
                    for (int xx = 0; xx < gray.cols; ++xx) {
                        double ddx = xx - lx, ddy = yy - ly;
                        if (ddx * ddx + ddy * ddy > (g.spacing * 0.31) * (g.spacing * 0.31)) continue;
                        const uint8_t* p = rgb.ptr<uint8_t>(yy) + (size_t)xx * 3;
                        int spread = (int)std::max({p[0], p[1], p[2]}) -
                                     (int)std::min({p[0], p[1], p[2]});
                        int lum = gray.at<uint8_t>(yy, xx);
                        // 彩色像素只有在「和棋子本体亮度几乎一样」时才当成噪声滤掉。
                        // 原来是一律按 spread>48 丢弃，结果把真正的红色手数（白子上的
                        // 18、黑子上的红字）也一起扔了 —— 那些格子上等于没有数字。
                        if (spread > 48 && std::abs((double)lum - bodyMed) < 26.0) continue;
                        bool isInk = (v == BLACK) ? (lum > thr) : (lum < thr);
                        if (isInk) ink.at<uint8_t>(yy, xx) = 255;
                    }
                }
            };

            struct GlyphComp { cv::Mat mask; cv::Rect bb; };
            auto componentsOf = [&]() {
                std::vector<GlyphComp> out;
                cv::Mat labels, stats, cents;
                int nl = cv::connectedComponentsWithStats(ink, labels, stats, cents, 8);
                for (int k = 1; k < nl; ++k) {
                    int area = stats.at<int>(k, cv::CC_STAT_AREA);
                    int bw = stats.at<int>(k, cv::CC_STAT_WIDTH);
                    int bh = stats.at<int>(k, cv::CC_STAT_HEIGHT);
                    double ccx = cents.at<double>(k, 0), ccy = cents.at<double>(k, 1);
                    if (area < 3 || bw > g.spacing * 0.38 || bh > g.spacing * 0.55) continue;
                    if (std::abs(ccx - lx) > g.spacing * 0.28 ||
                        std::abs(ccy - ly) > g.spacing * 0.28) continue;
                    out.push_back({ (labels == k), cv::Rect(stats.at<int>(k, cv::CC_STAT_LEFT),
                                                            stats.at<int>(k, cv::CC_STAT_TOP),
                                                            bw, bh) });
                }
                return out;
            };

            // Third mask: relative colour difference fused with the maximum channel
            // difference (adapted from screenshot_numbers.py::_read_patch). Used only when
            // both the fixed threshold and Otsu find no stroke, and only for single-frame
            // recognition (strict); the link path is unaffected. Handles two cases the old
            // thresholds miss: (1) low-contrast screenshots where the stone body and digits
            // have similar luminance; (2) coloured digits (red/blue move numbers or
            // annotations) where grayscale difference is small but channel difference is
            // large. Ring at 0.26..0.34 of the cell spacing (inside the body ring, avoiding
            // both strokes and edge shadows); use the gray difference along stone polarity
            // and take the maximum with 0.77 * max channel difference.
            auto contrastComps = [&]() {
                std::vector<GlyphComp> out;
                std::vector<cv::Vec3f> ring;
                const double rIn = g.spacing * 0.26, rOut = g.spacing * 0.34;
                for (int yy = 0; yy < rgb.rows; ++yy) {
                    for (int xx = 0; xx < rgb.cols; ++xx) {
                        const double ddx = xx - lx, ddy = yy - ly;
                        const double r = std::sqrt(ddx * ddx + ddy * ddy);
                        if (r < rIn || r > rOut) continue;
                        const uint8_t* p = rgb.ptr<uint8_t>(yy) + (size_t)xx * 3;
                        ring.emplace_back((float)p[0], (float)p[1], (float)p[2]);
                    }
                }
                if (ring.empty()) return out;
                float base[3];
                for (int c = 0; c < 3; ++c) {
                    std::vector<float> one;
                    one.reserve(ring.size());
                    for (const auto& q : ring) one.push_back(q[c]);
                    std::nth_element(one.begin(), one.begin() + one.size() / 2, one.end());
                    base[c] = one[one.size() / 2];
                }
                const float ref = base[0] * 0.114f + base[1] * 0.587f + base[2] * 0.299f;
                const double rad = g.spacing * 0.405;
                cv::Mat contrast(gray.size(), CV_32F, cv::Scalar(0));
                for (int yy = 0; yy < rgb.rows; ++yy) {
                    for (int xx = 0; xx < rgb.cols; ++xx) {
                        const double ddx = xx - lx, ddy = yy - ly;
                        if (ddx * ddx + ddy * ddy > rad * rad) continue;
                        const uint8_t* p = rgb.ptr<uint8_t>(yy) + (size_t)xx * 3;
                        const float b0 = p[0], g0 = p[1], r0 = p[2];
                        const float lum = b0 * 0.114f + g0 * 0.587f + r0 * 0.299f;
                        float delta, cmax;
                        if (v == BLACK) {
                            delta = lum - ref;
                            cmax = std::max({ b0 - base[0], g0 - base[1], r0 - base[2] }) * 0.77f;
                        } else {
                            delta = ref - lum;
                            cmax = std::max({ base[0] - b0, base[1] - g0, base[2] - r0 }) * 0.74f;
                        }
                        contrast.at<float>(yy, xx) = std::max(delta, cmax);
                    }
                }
                // 五档阈值扫描 + 跨档一致性（同样照抄他们的思路）：单档上偶尔凑出来的
                // 反光/木纹碎片，换一档就散了；只有两档给出同样数量、同样位置的部件才认。
                const float thr[5] = { 51.f, 76.f, 109.f, 150.f, 180.f };
                auto partsAt = [&](float t) {
                    std::vector<GlyphComp> parts;
                    cv::Mat mask;
                    cv::compare(contrast, t, mask, cv::CMP_GT);
                    cv::Mat labels, stats, cents;
                    const int nl = cv::connectedComponentsWithStats(mask, labels, stats, cents, 8);
                    for (int k = 1; k < nl; ++k) {
                        const int bw = stats.at<int>(k, cv::CC_STAT_WIDTH);
                        const int bh = stats.at<int>(k, cv::CC_STAT_HEIGHT);
                        const int area = stats.at<int>(k, cv::CC_STAT_AREA);
                        const int bx = stats.at<int>(k, cv::CC_STAT_LEFT);
                        const int by = stats.at<int>(k, cv::CC_STAT_TOP);
                        if (bh < std::max(6.0, 0.172 * g.spacing) || bh > 0.62 * g.spacing) continue;
                        const double ar = (double)bw / (double)std::max(1, bh);
                        if (ar < 0.16 || ar > 1.85) continue;
                        if (area < std::max(6.0, 0.88 * bh)) continue;   // 笔画必须「实」
                        if (bx <= 0 || by <= 0 || bx + bw >= rgb.cols || by + bh >= rgb.rows) continue;
                        const double ccx = cents.at<double>(k, 0), ccy = cents.at<double>(k, 1);
                        if (std::abs(ccy - ly) > 0.20 * g.spacing) continue;
                        if (std::abs(ccx - lx) > 0.34 * g.spacing) continue;
                        parts.push_back({ (labels == k), cv::Rect(bx, by, bw, bh) });
                    }
                    return parts;
                };
                for (int s = 0; s < 5; ++s) {
                    std::vector<GlyphComp> a = partsAt(thr[s]);
                    if (a.empty() || a.size() > 3) continue;
                    std::vector<GlyphComp> b = partsAt(s < 4 ? thr[s + 1] : thr[s]);
                    if (b.size() != a.size()) continue;
                    bool same = true;
                    for (size_t k = 0; k < a.size(); ++k)
                        if (std::abs(a[k].bb.x - b[k].bb.x) > 2 ||
                            std::abs(a[k].bb.y - b[k].bb.y) > 2) { same = false; break; }
                    if (!same) continue;
                    out.swap(a);
                    break;
                }
                return out;
            };

            // Mask ladder: primarily the fixed +/-58 threshold. An adaptive ink-ratio
            // threshold (solving for 13% ink) with two-hypothesis selection gained +1 on
            // 148 images but reduced move-number recall from 8 to 6 images and increased
            // per-image time by 30%, so keep the single path: fixed +/-58 -> Otsu ->
            // relative colour difference (single-frame only). Adaptivity is handled by the
            // supplementary mask with confidence gate and the aspect prior, both additive.
            const int fixedThr = std::max(1, std::min(254, (int)std::lround(bodyMed) + (v == BLACK ? 58 : -58)));
            buildInk(fixedThr);
            std::vector<GlyphComp> comps = componentsOf();
            if (comps.empty()) {
                // Otsu over the disc, clamped by the body median so a flat crop cannot
                // turn the stone itself into ink.
                int hist[256] = { 0 };
                long total = 0, sum = 0;
                for (int yy = 0; yy < gray.rows; ++yy) {
                    for (int xx = 0; xx < gray.cols; ++xx) {
                        double ddx = xx - lx, ddy = yy - ly;
                        if (ddx * ddx + ddy * ddy > (g.spacing * 0.31) * (g.spacing * 0.31)) continue;
                        int lv = gray.at<uint8_t>(yy, xx);
                        ++hist[lv]; ++total; sum += lv;
                    }
                }
                int otsu = 0;
                double bestVar = -1.0, mu0 = 0.0, mu1 = 0.0;
                long w0 = 0, s0 = 0;
                for (int t = 0; t < 256; ++t) {
                    if (!hist[t]) continue;
                    w0 += hist[t]; s0 += (long)hist[t] * t;
                    long w1 = total - w0;
                    if (!w1) break;
                    double m0 = (double)s0 / w0, m1 = (double)(sum - s0) / w1;
                    double var = (double)w0 * w1 * (m0 - m1) * (m0 - m1);
                    if (var > bestVar) { bestVar = var; mu0 = m0; mu1 = m1; otsu = t; }
                }
                int m = (int)std::lround(std::max(10.0, std::min(46.0, std::abs(mu1 - mu0) * 0.35)));
                int otsuThr = (v == BLACK) ? (int)std::max<double>(otsu, bodyMed + m)
                                           : (int)std::min<double>(otsu, bodyMed - m);
                otsuThr = std::max(1, std::min(254, otsuThr));
                buildInk(otsuThr);
                comps = componentsOf();
            }
            // 固定阈值 / Otsu 都没找到笔画 → 识图单帧再试一次相对色差掩膜。
            bool rescued = false;
            if (comps.empty() && strict) { comps = contrastComps(); rescued = !comps.empty(); }

            // A move number is at most three glyphs (1..361). Extra blobs from glare
            // or wood grain are dropped by ink mass, then the survivors must still fit
            // inside the stone: a real 3-digit number spans well under one cell.
            auto finish = [&](std::vector<GlyphComp> cp) {
                std::vector<digitocr::StoneCandidate> out;
                if (cp.empty()) { comps.clear(); return out; }
                std::sort(cp.begin(), cp.end(), [](const GlyphComp& x1, const GlyphComp& x2) {
                    return cv::countNonZero(x1.mask) > cv::countNonZero(x2.mask);
                });
                if (cp.size() > 3) cp.resize(3);
                std::sort(cp.begin(), cp.end(), [](const GlyphComp& x1, const GlyphComp& x2) {
                    return x1.bb.x < x2.bb.x;
                });
                while (cp.size() > 1) {
                    const double span = (cp.back().bb.x + cp.back().bb.width) - cp.front().bb.x;
                    if (span <= g.spacing * 0.80) break;
                    cp.pop_back();          // rightmost outlier
                }
                comps = cp;
                std::vector<std::vector<digitocr::DigitCandidate>> per;
                per.reserve(cp.size());
                for (const auto& c : cp) {
                    const cv::Mat g24 = digitocr::cnnInput(gray, c.bb, v == BLACK);
                    per.push_back(digitocr::classify(c.mask, g24));
                }
                const int nGlyph = (int)per.size();
                std::function<void(int, int, double)> comb =
                    [&](int k, int val, double sum) {
                        if (k == nGlyph) {
                            if (val >= 1 && val <= 361) out.push_back({ val, sum / nGlyph });
                            return;
                        }
                        for (const auto& dc : per[k])
                            comb(k + 1, val * 10 + (dc.d - '0'), sum + dc.score);
                    };
                comb(0, 0, 0.0);
                std::sort(out.begin(), out.end(),
                          [](const digitocr::StoneCandidate& x1, const digitocr::StoneCandidate& x2) {
                              return x1.score < x2.score;
                          });
                if (out.size() > 14) out.resize(14);
                return out;
            };
            std::vector<digitocr::StoneCandidate> cands = finish(comps);
            // ★ 补读出来的笔画必须「认得出来」才算数：实测不带这道闸，16 张原本
            //   「无手数→自由模式（判对）」的图会被反光碎片凑成假手数，被迫进 1..N
            //   序列模式后判错（143 → 140）。假笔画的分类分数普遍在 0.4~0.5，
            //   真数字（哪怕低对比）CNN 仍然给 ≤0.33 —— 用它当闸门正好分开。
            if (rescued) {
                std::vector<digitocr::StoneCandidate> keep;
                for (const auto& c : cands)
                    if (c.score <= 0.33) keep.push_back(c);
                cands.swap(keep);
                if (cands.empty()) comps.clear();
            }
            if (!comps.empty()) ++nComps;
            if (!cands.empty()) ++nCands;
            int num = cands.empty() ? 0 : cands[0].n;
            int conf = cands.empty() ? 0 : digitocr::scoreToConf(cands[0].score);

            double dx = i - cx, dy = j - cy;
            double rank = dx*dx + dy*dy;
            items.push_back({ i, j, (v == BLACK ? 1 : 2), num, conf, rank, cands,
                              !comps.empty() });
        }
    }

    // Do not assign hard move numbers when only some stones carry digits. Using
    // numbered stones (>=60%) as anchors and filling the rest outward changed 14
    // previously correct boards on 148 samples into wrong sequences (guessed 1..N
    // can violate the five-in-a-row termination rule). Assign 1..N only when every
    // stone has a printed number; otherwise sort all stones by distance from the
    // centre.
    const int N = (int)items.size();
    bool numbered = (N > 0);
    for (const auto& it : items) if (!it.ink) { numbered = false; break; }

    // 全局约束：黑子奇数手、白子偶数手，序号 1..N 各用一次。
    std::vector<int> assign(N, 0);
    std::vector<char> usedNum(N + 1, 0), usedStone(N, 0);
    if (numbered) {
        const double BIG = 1e6;
        std::vector<std::vector<double>> cost(N, std::vector<double>(N, BIG));
        // Odd numbers can only sit on black stones, even ones on white. The colour
        // reader is the weaker signal, but letting digits overrule it made the board
        // worse on real screenshots (20% vs 58%), so the constraint stays hard and a
        // wrong colour is treated as a stone-reading problem, not a digit problem.
        for (int k = 0; k < N; ++k) {
            const int want = (items[k].c == 1) ? 1 : 2;
            for (const auto& cd : items[k].cands) {
                if (cd.n < 1 || cd.n > N) continue;
                if (((cd.n % 2) ? 1 : 2) != want) continue;
                double& cell = cost[k][cd.n - 1];
                if (cd.score < cell) cell = cd.score;
            }
        }
        const std::vector<int> sol = hungarian(cost);
        for (int k = 0; k < N; ++k) {
            const int j = (k < (int)sol.size()) ? sol[k] : -1;
            if (j >= 0 && j < N && cost[k][j] < BIG * 0.5) {
                assign[k] = j + 1;
                usedNum[j + 1] = 1;
                usedStone[k] = 1;
            }
        }
        // Numbers nobody claimed go to the closest-to-centre stone of that colour;
        // every already-matched stone keeps its number.
        for (int n = 1; n <= N; ++n) {
            if (usedNum[n]) continue;
            const int want = (n % 2) ? 1 : 2;
            int best = -1;
            double bestRank = 1e18;
            for (int k = 0; k < N; ++k) {
                if (usedStone[k] || items[k].c != want) continue;
                if (items[k].rank < bestRank) { bestRank = items[k].rank; best = k; }
            }
            if (best >= 0) {
                assign[best] = n;
                usedNum[n] = 1;
                usedStone[best] = 1;
            }
        }
    }

    // A sequence numbered 1..N is not necessarily in the right order. Real games
    // end at five in a row, so replay the sequence by move number: if five appears
    // before the final two moves, the numbering contains an error (often one stone
    // has the wrong colour). Prefer no numbering over a wrong numbering. This only
    // falls back to centre-out ordering; stones and colours are preserved.
    if (numbered && N > 2) {
        std::vector<unsigned char> occ((size_t)n * n, 0);
        std::vector<int> byNum((size_t)N + 1, -1);
        for (int k = 0; k < N; ++k)
            if (assign[k] > 0 && assign[k] <= N) byNum[assign[k]] = k;
        bool illegal = false;
        static const int kDir[4][2] = { { 1, 0 }, { 0, 1 }, { 1, 1 }, { 1, -1 } };
        for (int turn = 1; turn <= N && !illegal; ++turn) {
            const int idx = byNum[turn];
            if (idx < 0) break;
            const int px = items[idx].x, py = items[idx].y;
            if (px < 0 || py < 0 || px >= n || py >= n) break;
            const unsigned char own = (unsigned char)items[idx].c;
            occ[(size_t)py * n + px] = own;
            if (turn >= N - 1) break;      // 最后两手成五算合法（含刚终局的那一手）
            for (int d = 0; d < 4 && !illegal; ++d) {
                int run = 1;
                for (int s = 1; s <= 8; ++s) {
                    const int qx = px - kDir[d][0] * s, qy = py - kDir[d][1] * s;
                    if (qx < 0 || qy < 0 || qx >= n || qy >= n) break;
                    if (occ[(size_t)qy * n + qx] != own) break;
                    ++run;
                }
                for (int s = 1; s <= 8; ++s) {
                    const int qx = px + kDir[d][0] * s, qy = py + kDir[d][1] * s;
                    if (qx < 0 || qy < 0 || qx >= n || qy >= n) break;
                    if (occ[(size_t)qy * n + qx] != own) break;
                    ++run;
                }
                if (run >= 5) illegal = true;
            }
        }
        if (illegal) numbered = false;
    }

    bool numbersOk = numbered && (N > 0);
    for (int k = 0; k < N; ++k) {
        if (assign[k] <= 0) { numbersOk = false; break; }
    }
    for (int k = 0; k < N; ++k) {
        if (!numbersOk) { items[k].n = 0; items[k].conf = 0; continue; }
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
    if (dperf) {
        const long long dt1 = (long long)(cv::getTickCount() * 1000 / cv::getTickFrequency());
        fprintf(stderr, "[perf] digits stones=%d glyph=%d cands=%d tpl=%d total=%lldms\n",
                (int)items.size(), nComps, nCands, (int)digitocr::templates().size(), dt1 - dt0);
    }
    return arr;
}

}  
