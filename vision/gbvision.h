/* Vision - boardvision. */


#pragma once

#include "gb.h"

namespace gb {

struct GeoLike {
    int size = 15;
    double spacing = 0.0;
    std::vector<double> x_lines;
    std::vector<double> y_lines;
};

// 同步算法识别参数（照抄 synchronization/lizzieyzy-next-readboard 的
// RecognitionThresholds 默认值；由宿主连线窗口「识别参数」浮层配置）。
struct SyncRecogParams {
    int grayOffset = 50;
    int blackOffset = 96;
    int whiteOffset = 96;
    int blackPercent = 33;
    int whitePercent = 33;
};

// 单格统计（百分比 + trueWhite 证据）
struct SyncCell {
    int blackPercent = 0, whitePercent = 0;
    int pureWhitePercent = 0, almostWhitePercent = 0;
    bool trueWhite = false;
};
SyncCell syncCellInfo(const cv::Mat& rgb, int sx, int sy, int w, int h,
                      const SyncRecogParams& p);

// 同步算法棋盘定位：返回交点线(xLines/yLines)与平均格距；失败返回 false（上层回退自适应找盘）
bool locateBoardSync(const cv::Mat& rgb, int size,
                     std::vector<double>& xLines, std::vector<double>& yLines,
                     double& spacing, Json& diag);

// Sync per-cell stone reader -> int8_t board matrix (EMPTY=0 / BLACK=1 / WHITE=-1).
// allowRelax: when the whole board yields zero stones, re-judge once with
// 0.6 * this frame's peak as the temporary threshold (for small stones whose
// diameter is ~0.3 of cell spacing, occupying ~28% < default 33%). Enabled only
// on the single-frame path (forceSync); steady-state link mode is unchanged.
void readStonesSync(const cv::Mat& crop, const GeoLike& g, const SyncRecogParams& p,
                    cv::Mat& board, Json& diag, bool allowRelax = false);

// Local-contrast stone reader (third classifier, targets theme changes). The
// sync algorithm uses absolute thresholds (black <=96, white >=255-whiteOffset)
// and only fits wood-coloured boards: light boards have empty-cell background
// >=159 so empty cells read as white; on dark boards black stones are barely
// darker than background and disappear. Use each intersection's local
// background: compare the centre 4 patches with the 4 diagonal corner patches
// and set the threshold adaptively from the board-wide p90 of |difference|.
// Used only for single-frame recognition (forceSync) and only when the sync
// result looks untrustworthy.
void readStonesLocal(const cv::Mat& crop, const GeoLike& g, cv::Mat& board, Json& diag);

// Grid-line occlusion reader (fourth classifier, targets white-on-light and
// same-colour boards). Empty cells keep the cross grid lines (large diag-arm);
// stones cover them (diag-arm ~ 0), independent of colour. Classify black/white
// by stone interior vs four corner backgrounds. Gives up when lines are not
// visible (occl=false).
void readStonesOcclusion(const cv::Mat& crop, const GeoLike& g, cv::Mat& board,
                         Json& diag, const SyncRecogParams& p);

// Adaptive stone reader (fifth classifier). Uses relative criteria instead of
// absolute thresholds: occupancy from whether grid lines are suppressed
// (|arm-diag| relative to board median), colour from the centre-vs-corners
// luminance difference split by 2-means. Handles dark green and coloured themes
// where the original five thresholds mark the whole board black.
void readStonesAdaptive(const cv::Mat& crop, const GeoLike& g, cv::Mat& board, Json& diag);

// 读棋子上的手数序号；返回按「手数（若能全部读出）/ 中心向外」排好的着法数组。
// 每项：{x,y,c(1黑2白),n(0=未读出),conf}
// ★ strict=true 只在识图单帧启用（多花一点时间补读低对比/彩色数字），连线稳态传 false。
Json readStoneMoveNumbers(const cv::Mat& crop, const GeoLike& g, cv::Mat& board,
                          bool strict = false);

struct BgEstimate {
    cv::Mat field;      
    int bg0 = 200;      
    double sigma = 0.0; 
};

double noiseSigma(const cv::Mat& diff16);

BgEstimate estimateBackground(const cv::Mat& gray, double spacing);

bool plateauLikeMed(double outMed, double ref);
bool quadsPlateauVals(const std::vector<double>& quadMeds, double ref);
bool plateauGateVeto(bool outPlateau, double ref, double edge);

void readStonesAdaptive(const cv::Mat& rgb, const GeoLike& geo,
                        cv::Mat& board, cv::Mat& conf, Json& diag);

int stripBorderArtifacts(cv::Mat& board, cv::Mat* conf, double minRatio = 0.80);
Json invariants(const cv::Mat& board);

cv::Mat autoCanny(const cv::Mat& gray, double sigma = 0.33);

bool locateGridHough(const cv::Mat& gray, int lineCount,
                     std::vector<double>& xs, std::vector<double>& ys, double& residual);

struct DetectionError {
    std::string msg;
    explicit DetectionError(const std::string& m) : msg(m) {}
};

Geometry locateBoard(const cv::Mat& rgb, int lineCount);
Geometry geometryFromRect(const cv::Mat& rgb, int x1, int y1, int x2, int y2,
                          int lineCount, const std::string& source, bool lock);
double gridLiveness(const cv::Mat& rgb, const Geometry& geo);
void readStonesLegacy(const cv::Mat& rgb, const Geometry& geo, int bgLevel,
                      cv::Mat& board, cv::Mat& conf);

struct ScanResult {
    bool ok = true;
    bool found = false;
    double ox = 0, oy = 0;             
    Json geometry;                     
    Json boardRect;                    
    std::vector<std::pair<int, int>> black, white;   
    Json moveOrder;                     // 棋子手数序号 / 中心向外兜底排序
    bool suspect = false;
    int multiBoard = 0;
    Json diag;
    cv::Mat crop;                      
};

bool captureScreen(cv::Mat& rgb, int& ox, int& oy);

// 只抓指定矩形（CPU/GDI）：连线稳态每拍只看已框定区域，免去整屏抓取+全屏转换的固定开销。
// 越界或抓取失败返回 false，调用方回退整屏 captureScreen。
bool captureScreenRect(cv::Mat& rgb, int& ox, int& oy, int x, int y, int w, int h);

struct ScanHint { bool has = false; double x = 0, y = 0, w = 0, h = 0; };
struct ExcludeRect { int x = 0, y = 0, w = 0, h = 0; };

struct LockedGeo {
    bool has = false;
    std::vector<double> xLines, yLines;    
    double spacing = 0;
};

// forceSync: use the sync stone reader even on a single frame. The link window
// processes continuous frames: the first frame uses local localisation and the
// local reader, and from the second frame (geometry reuse) it switches to sync.
// The image window handles independent single images; without forceSync it
// would never enter the sync branch and the five recognition thresholds would
// have no effect. forceSync bypasses the liveness gate to use sync directly
// (inside sync, a swamped all-one-colour result still falls back to the local
// reader).
ScanResult scanOnce(const cv::Mat* rgbIn, int size, const ScanHint& hint,
                    const std::vector<ExcludeRect>& exclude, bool probe,
                    const std::vector<int>* region,
                    const LockedGeo* locked = nullptr,
                    const SyncRecogParams* sync = nullptr,
                    bool forceSync = false);

struct BoardRectCand {
    double x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    double step = 0;
    double score = 0;
};
std::vector<BoardRectCand> snapBoardRects(const cv::Mat& gray, int lineCount, int topn);

Json recognize(const std::string& imageB64, int size, bool allowSnap = true);

Json recognizeWulin(const Json& geo, const Json& win, int size);

}  
