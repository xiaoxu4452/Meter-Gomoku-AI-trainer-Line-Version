/* Tiny CNN inference (digits on stones, stone colour patches). */

#pragma once

#include <opencv2/core.hpp>

namespace gb {
namespace cnn {

// Loads the quantised weights on first use; always true afterwards.
bool ready();

// 24x24 CV_32FC1, ink bright, 0..1. Returns 0..9, or -1 for "no digit".
int digitClassify(const cv::Mat& g24, float* conf, float* margin);

// Raw class probabilities (0..9, then "none" at index 10). The global move-order
// solver needs the runner-up digits, not just the argmax.
void digitProbs(const cv::Mat& g24, float* p11);

// 24x24 CV_32FC3 in BGR, 0..1. Returns 0 empty, 1 black, 2 white.
int stoneClassify(const cv::Mat& bgr24, float* conf, float* pEmpty);

}  // namespace cnn
}  // namespace gb
