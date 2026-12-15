/* Tiny CNN forward pass for the vision pipeline.
 *
 * Two models share one layout (24x24 input, 3 conv + 2 dense):
 *   digit: 1 channel grey glyph, ink bright  -> 0..9 or "none"
 *   stone: 3 channel BGR intersection patch  -> empty / black / white
 *
 * Weights are int8 with one scale per tensor (train/export_weights.py). They are
 * dequantised once into static buffers: ~50k weights per net, so the float copy is
 * ~200 KB and the inner loops stay branch-free on the quantisation side.
 */

#include "gbvision.h"
#include "gbcnn.h"
#include "gbcnn_weights.h"

#include <cmath>
#include <cstring>
#include <vector>

namespace gb {
namespace cnn {

namespace {

struct Layer {
    int cin = 0, cout = 0;
    std::vector<float> w, b;
};

struct Net {
    Layer conv[3];
    Layer fc[2];
    int cin = 1, cls = 11;
    bool built = false;
};

Net g_digit, g_stone;

void buildLayer(Layer& L, const signed char* q, float scale, const float* b, int cin, int cout, int k) {
    L.cin = cin;
    L.cout = cout;
    const size_t n = (size_t)cin * cout * k * k;
    L.w.resize(n);
    for (size_t i = 0; i < n; ++i) L.w[i] = (float)q[i] * scale;
    L.b.assign(b, b + cout);
}

void build(Net& net, const signed char* const* W, const float* scale, const float* const* B,
           int cin, int cls) {
    const int cs[3] = { 16, 32, 48 };
    int c = cin;
    for (int i = 0; i < 3; ++i) {
        buildLayer(net.conv[i], W[i], scale[i], B[i], c, cs[i], 3);
        c = cs[i];
    }
    buildLayer(net.fc[0], W[3], scale[3], B[3], 48 * 3 * 3, 64, 1);
    buildLayer(net.fc[1], W[4], scale[4], B[4], 64, cls, 1);
    net.cin = cin;
    net.cls = cls;
    net.built = true;
}

void initOnce() {
    static bool done = false;
    if (done) return;
    done = true;
    build(g_digit, kDigitW, kDigitScale, kDigitB, 1, 11);
    build(g_stone, kStoneW, kStoneScale, kStoneB, 3, 3);
}

// 3x3 conv, pad 1, stride 1, fused ReLU. Channel-major (C,H,W) layout.
// Padding must be zero padding: train/nn.py _im2col uses np.pad's default
// constant(0), whereas the old code replicated edges (ym=0 / xp=w-1). The same
// weights scored 99.9% in Python but classified empty cells as black in C++;
// border differences propagate through three convolution layers.
void conv3(const float* in, int cin, int h, int w, const Layer& L, float* out) {
    for (int oc = 0; oc < L.cout; ++oc) {
        float* o = out + (size_t)oc * h * w;
        const float* wc = L.w.data() + (size_t)oc * cin * 9;
        const float bias = L.b[oc];
        for (int y = 0; y < h; ++y) {
            const bool hasUp = (y > 0), hasDn = (y + 1 < h);
            for (int x = 0; x < w; ++x) {
                const bool hasLf = (x > 0), hasRt = (x + 1 < w);
                float s = bias;
                for (int ic = 0; ic < cin; ++ic) {
                    const float* r0 = in + ((size_t)ic * h + (hasUp ? y - 1 : y)) * w;
                    const float* r1 = in + ((size_t)ic * h + y) * w;
                    const float* r2 = in + ((size_t)ic * h + (hasDn ? y + 1 : y)) * w;
                    const float* k = wc + ic * 9;
                    if (hasUp) {
                        if (hasLf) s += r0[x - 1] * k[0];
                        s += r0[x] * k[1];
                        if (hasRt) s += r0[x + 1] * k[2];
                    }
                    if (hasLf) s += r1[x - 1] * k[3];
                    s += r1[x] * k[4];
                    if (hasRt) s += r1[x + 1] * k[5];
                    if (hasDn) {
                        if (hasLf) s += r2[x - 1] * k[6];
                        s += r2[x] * k[7];
                        if (hasRt) s += r2[x + 1] * k[8];
                    }
                }
                o[y * w + x] = s > 0.f ? s : 0.f;
            }
        }
    }
}

void pool2(const float* in, int c, int h, int w, std::vector<float>& out, int& oh, int& ow) {
    oh = h / 2;
    ow = w / 2;
    out.resize((size_t)c * oh * ow);
    for (int k = 0; k < c; ++k) {
        const float* src = in + (size_t)k * h * w;
        float* dst = out.data() + (size_t)k * oh * ow;
        for (int y = 0; y < oh; ++y) {
            for (int x = 0; x < ow; ++x) {
                float a = src[(2 * y) * w + 2 * x];
                float b = src[(2 * y) * w + 2 * x + 1];
                float cc = src[(2 * y + 1) * w + 2 * x];
                float d = src[(2 * y + 1) * w + 2 * x + 1];
                dst[y * ow + x] = std::max(std::max(a, b), std::max(cc, d));
            }
        }
    }
}

void dense(const float* in, const Layer& L, bool relu, float* out) {
    for (int o = 0; o < L.cout; ++o) {
        const float* w = L.w.data() + (size_t)o * L.cin;
        float s = L.b[o];
        for (int i = 0; i < L.cin; ++i) s += in[i] * w[i];
        out[o] = (relu && s < 0.f) ? 0.f : s;
    }
}

void forward(const Net& net, const float* x, float* logits) {
    std::vector<float> a, p;
    a.resize((size_t)net.conv[0].cout * 24 * 24);
    conv3(x, net.cin, 24, 24, net.conv[0], a.data());
    int h = 0, w = 0;
    pool2(a.data(), net.conv[0].cout, 24, 24, p, h, w);

    const size_t s1 = (size_t)net.conv[1].cout * h * w;
    a.assign(s1, 0.f);
    conv3(p.data(), net.conv[1].cin, h, w, net.conv[1], a.data());
    pool2(a.data(), net.conv[1].cout, h, w, p, h, w);

    const size_t s2 = (size_t)net.conv[2].cout * h * w;
    a.assign(s2, 0.f);
    conv3(p.data(), net.conv[2].cin, h, w, net.conv[2], a.data());
    pool2(a.data(), net.conv[2].cout, h, w, p, h, w);

    float f1[64], f2[16];
    dense(p.data(), net.fc[0], true, f1);
    dense(f1, net.fc[1], false, f2);
    for (int i = 0; i < net.cls; ++i) logits[i] = f2[i];
}

void softmax(const float* z, int n, float* p) {
    float m = z[0];
    for (int i = 1; i < n; ++i) m = std::max(m, z[i]);
    float s = 0.f;
    for (int i = 0; i < n; ++i) {
        p[i] = std::exp(z[i] - m);
        s += p[i];
    }
    for (int i = 0; i < n; ++i) p[i] /= (s > 0.f ? s : 1.f);
}

}  // namespace

bool ready() {
    initOnce();
    return g_digit.built && g_stone.built;
}

void digitProbs(const cv::Mat& g24, float* p) {
    initOnce();
    for (int i = 0; i < 11; ++i) p[i] = 0.f;
    if (!g_digit.built || g24.empty() || g24.type() != CV_32FC1 ||
        g24.cols != 24 || g24.rows != 24) return;
    float logits[11];
    forward(g_digit, g24.ptr<float>(0), logits);
    softmax(logits, 11, p);
}

int digitClassify(const cv::Mat& g24, float* conf, float* margin) {
    initOnce();
    if (!g_digit.built || g24.empty() || g24.type() != CV_32FC1 ||
        g24.cols != 24 || g24.rows != 24) return -1;
    float p[11];
    digitProbs(g24, p);
    int best = 0;
    for (int i = 1; i < 11; ++i) if (p[i] > p[best]) best = i;
    float second = 0.f;
    for (int i = 0; i < 11; ++i) if (i != best && p[i] > second) second = p[i];
    if (conf) *conf = p[best];
    if (margin) *margin = p[best] - second;
    return best == 10 ? -1 : best;
}

int stoneClassify(const cv::Mat& bgr24, float* conf, float* pEmpty) {
    initOnce();
    if (!g_stone.built || bgr24.empty() || bgr24.cols != 24 || bgr24.rows != 24 ||
        bgr24.type() != CV_32FC3) return -1;
    std::vector<float> x(3 * 24 * 24);
    for (int y = 0; y < 24; ++y) {
        const cv::Vec3f* row = bgr24.ptr<cv::Vec3f>(y);
        for (int x2 = 0; x2 < 24; ++x2) {
            x[(size_t)0 * 576 + y * 24 + x2] = row[x2][0];
            x[(size_t)1 * 576 + y * 24 + x2] = row[x2][1];
            x[(size_t)2 * 576 + y * 24 + x2] = row[x2][2];
        }
    }
    float logits[3], p[3];
    forward(g_stone, x.data(), logits);
    softmax(logits, 3, p);
    int best = 0;
    for (int i = 1; i < 3; ++i) if (p[i] > p[best]) best = i;
    if (conf) *conf = p[best];
    if (pEmpty) *pEmpty = p[0];
    return best;
}

}  // namespace cnn
}  // namespace gb
