// SSIMULACRA 2, ported from libjxl (tools/ssimulacra2.cc and tools/gauss_blur.cc):
//
// Copyright (c) the JPEG XL Project Authors. All rights reserved.
//
// Redistribution and use in source and binary forms, with or without modification, are permitted provided that the
// following conditions are met:
//
// 1. Redistributions of source code must retain the above copyright notice, this list of conditions and the following
//    disclaimer.
// 2. Redistributions in binary form must reproduce the above copyright notice, this list of conditions and the
//    following disclaimer in the documentation and/or other materials provided with the distribution.
// 3. Neither the name of the copyright holder nor the names of its contributors may be used to endorse or promote
//    products derived from this software without specific prior written permission.
//
// THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES,
// INCLUDING, BUT NOT LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
// DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
// SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
// SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY,
// WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
// OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
//
// SSIMULACRA 2 (Structural SIMilarity Unveiling Local And Compression Related Artifacts) was developed by Jon Sneyers
// (Cloudinary). The images are converted to the XYB color space (rescaled to about 0..1, with B-Y instead of B); at 6
// scales (1:1 to 1:32, downscaled in linear RGB), 3 error maps are computed for each component: SSIM without the
// gamma correction term, "ringing" (edges in the distorted image where the original is smooth) and "blurring"
// (edges in the original where the distorted image is smooth). The 1-norm and 4-norm of each of the 54 maps are
// weighted, summed and mapped to the final score.
//
// Differences from the reference, all for determinism (the same score on every platform): scalar code with no fused
// multiply-add, and the C library's pow, cbrt, exp and log replaced by the functions below, which use only the basic
// IEEE operations (correctly rounded everywhere). The scores agree with the reference within a small fraction of a
// point.

#include "ssimulacra2.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

// Contracting a * b + c into one fused operation changes the rounding, and compilers decide that per target.
#if defined(__clang__)
#pragma STDC FP_CONTRACT OFF
#elif defined(_MSC_VER)
#pragma fp_contract(off)
#endif

namespace ssimulacra2 {
namespace {

using std::vector;

// --- Deterministic elementary functions ---

constexpr double kLn2 = 0.69314718055994530942;
constexpr double kLog2e = 1.44269504088896340736;

// Natural logarithm of a positive finite x.
double Log(double x) {
  int e;
  double m = std::frexp(x, &e);  // x = m * 2^e, m in [0.5, 1)
  if (m < 0.70710678118654752440) {
    m *= 2;
    e--;
  }
  // log(m) = 2 * (s + s^3 / 3 + s^5 / 5 + ...) with |s| < 0.172: the terms below leave an error under 1e-19.
  const double s = (m - 1) / (m + 1);
  const double s2 = s * s;
  double sum = 0;
  for (int k = 25; k >= 1; k -= 2)
    sum = sum * s2 + 1.0 / k;
  return 2 * s * sum + e * kLn2;
}

double Exp(double x) {
  if (x < -745)
    return 0;
  if (x > 709)
    return std::numeric_limits<double>::infinity();
  // x = k * ln(2) + r with |r| <= ln(2) / 2; e^r by its Taylor series.
  const double k = std::floor(x * kLog2e + 0.5);
  const double r = x - k * kLn2;
  double sum = 1;
  for (int n = 20; n >= 1; n--)
    sum = 1 + sum * r / n;
  return std::ldexp(sum, static_cast<int>(k));
}

// x^p for x >= 0.
double Pow(double x, double p) {
  return x > 0 ? Exp(p * Log(x)) : 0;
}

// Cube root of x >= 0.
double Cbrt(double x) {
  if (!(x > 0))
    return 0;
  int e;
  double m = std::frexp(x, &e);
  // Make the exponent a multiple of 3: m in [0.5, 4).
  int rem = e % 3;
  if (rem < 0)
    rem += 3;
  m = std::ldexp(m, rem);
  e -= rem;
  // Newton's method from a linear first guess (within 20 %): each step squares the relative error.
  double y = 0.7 + 0.24 * m;
  for (int i = 0; i < 6; i++)
    y = (2 * y + m / (y * y)) / 3;
  return std::ldexp(y, e / 3);
}

// sRGB transfer function, encoded 0..1 to linear 0..1.
float SrgbToLinear(float v) {
  const double d = v;
  if (d <= 0.04045)
    return static_cast<float>(d / 12.92);
  return static_cast<float>(Pow((d + 0.055) / 1.055, 2.4));
}

struct SrgbTable {
  float value[256];
  SrgbTable() {
    for (int i = 0; i < 256; i++)
      value[i] = SrgbToLinear(i / 255.0f);
  }
};

const SrgbTable& LinearTable() {
  static const SrgbTable table;
  return table;
}

// --- Images ---

struct Plane {
  size_t width = 0, height = 0;
  vector<float> data;

  void Resize(size_t w, size_t h) {
    width = w;
    height = h;
    data.resize(w * h);
  }
  float* Row(size_t y) { return data.data() + y * width; }
  const float* Row(size_t y) const { return data.data() + y * width; }
};

struct Image3 {
  Plane plane[3];

  size_t width() const { return plane[0].width; }
  size_t height() const { return plane[0].height; }
  void Resize(size_t w, size_t h) {
    for (auto& p : plane)
      p.Resize(w, h);
  }
  void Clear() {
    for (auto& p : plane) {
      p.data.clear();
      p.data.shrink_to_fit();
    }
  }
};

// Linear RGB of an 8-bit sRGB RGBA image, blended over |background| (sRGB encoded) where it is not opaque. The blend
// happens in the sRGB encoding, as in the reference.
void ToLinear(const uint8_t* rgba, size_t width, size_t height, float background, Image3* out) {
  out->Resize(width, height);
  const SrgbTable& table = LinearTable();
  const float background_linear = SrgbToLinear(background);
  const size_t pixels = width * height;
  for (size_t i = 0; i < pixels; i++) {
    const uint8_t* p = rgba + i * 4;
    for (int c = 0; c < 3; c++) {
      float v;
      if (p[3] == 255) {
        v = table.value[p[c]];
      } else if (p[3] == 0) {
        v = background_linear;
      } else {
        const float a = p[3] / 255.0f;
        v = SrgbToLinear(a * (p[c] / 255.0f) + (1.f - a) * background);
      }
      out->plane[c].data[i] = v;
    }
  }
}

// 2x2 box downscale; the last row and column repeat for odd sizes.
void Downsample(const Image3& in, Image3* out) {
  const size_t out_width = (in.width() + 1) / 2;
  const size_t out_height = (in.height() + 1) / 2;
  out->Resize(out_width, out_height);
  const float normalize = 1.0f / 4;
  for (int c = 0; c < 3; c++) {
    for (size_t oy = 0; oy < out_height; oy++) {
      float* row_out = out->plane[c].Row(oy);
      for (size_t ox = 0; ox < out_width; ox++) {
        float sum = 0.0f;
        for (size_t iy = 0; iy < 2; iy++) {
          for (size_t ix = 0; ix < 2; ix++) {
            const size_t x = std::min(ox * 2 + ix, in.width() - 1);
            const size_t y = std::min(oy * 2 + iy, in.height() - 1);
            sum += in.plane[c].Row(y)[x];
          }
        }
        row_out[ox] = sum * normalize;
      }
    }
  }
}

// Opsin absorbance (libjxl lib/jxl/cms/opsin_params.h).
constexpr float kM02 = 0.078f;
constexpr float kM00 = 0.30f;
constexpr float kM01 = 1.0f - kM02 - kM00;
constexpr float kM12 = 0.078f;
constexpr float kM10 = 0.23f;
constexpr float kM11 = 1.0f - kM12 - kM10;
constexpr float kM20 = 0.24342268924547819f;
constexpr float kM21 = 0.20476744424496821f;
constexpr float kM22 = 1.0f - kM20 - kM21;
constexpr float kOpsinBias = 0.0037930732552754493f;

// Linear RGB to XYB (lib/jxl/enc_xyb.cc), then rescaled to about 0..1 with B-Y (MakePositiveXYB).
void ToPositiveXyb(const Image3& in, Image3* out) {
  out->Resize(in.width(), in.height());
  const float neg_bias_cbrt = -static_cast<float>(Cbrt(kOpsinBias));
  const size_t pixels = in.width() * in.height();
  for (size_t i = 0; i < pixels; i++) {
    const float r = in.plane[0].data[i];
    const float g = in.plane[1].data[i];
    const float b = in.plane[2].data[i];
    float mixed0 = kM00 * r + (kM01 * g + (kM02 * b + kOpsinBias));
    float mixed1 = kM10 * r + (kM11 * g + (kM12 * b + kOpsinBias));
    float mixed2 = kM20 * r + (kM21 * g + (kM22 * b + kOpsinBias));
    mixed0 = static_cast<float>(Cbrt(std::max(mixed0, 0.0f))) + neg_bias_cbrt;
    mixed1 = static_cast<float>(Cbrt(std::max(mixed1, 0.0f))) + neg_bias_cbrt;
    mixed2 = static_cast<float>(Cbrt(std::max(mixed2, 0.0f))) + neg_bias_cbrt;
    const float x = 0.5f * (mixed0 - mixed1);
    const float y = 0.5f * (mixed0 + mixed1);
    out->plane[2].data[i] = (mixed2 - y) + 0.55f;
    out->plane[0].data[i] = x * 14.f + 0.42f;
    out->plane[1].data[i] = y + 0.01f;
  }
}

// --- Gaussian blur, sigma 1.5 ---
//
// The recursive approximation of libjxl (Charalampidis 2016, "Recursive Implementation of the Gaussian Filter Using
// Truncated Cosine Functions"): three second-order filters, with the image taken as zero outside. The coefficients are
// what CreateRecursiveGaussian(1.5) computes, rounded to float, written exactly.
constexpr ptrdiff_t kRadius = 5;
constexpr float kN2[3] = { 0x1.c4fa84p-5f, -0x1.e1fd7ap-5f, 0x1.a8894ap-7f };
constexpr float kD1[3] = { -0x1.e6f0e2p+0f, -0x1.2cf230p+0f, -0x1.1a6264p-53f };

class Blur {
 public:
  // |in| into |out| (same size, distinct).
  void operator()(const Plane& in, Plane* out) {
    const size_t width = in.width, height = in.height;
    temp_.Resize(width, height);
    out->Resize(width, height);
    for (size_t y = 0; y < height; y++)
      Horizontal(in.Row(y), temp_.Row(y), static_cast<ptrdiff_t>(width));
    Vertical(temp_, out);
  }

 private:
  static void Horizontal(const float* in, float* out, ptrdiff_t size) {
    float prev[3] = { 0, 0, 0 }, prev2[3] = { 0, 0, 0 };
    for (ptrdiff_t n = -kRadius + 1; n < size; n++) {
      const ptrdiff_t left = n - kRadius - 1;
      const ptrdiff_t right = n + kRadius - 1;
      const float sum = (left >= 0 ? in[left] : 0.0f) + (right < size ? in[right] : 0.0f);
      float y[3];
      for (int k = 0; k < 3; k++) {
        y[k] = kN2[k] * sum + (-(kD1[k] * prev[k]) - prev2[k]);
        prev2[k] = prev[k];
        prev[k] = y[k];
      }
      if (n >= 0)
        out[n] = y[0] + (y[1] + y[2]);
    }
  }

  // The same filter down every column at once.
  void Vertical(const Plane& in, Plane* out) {
    const size_t width = in.width;
    const ptrdiff_t height = static_cast<ptrdiff_t>(in.height);
    state_.assign(width * 6, 0.0f);
    float* prev[3] = { &state_[0], &state_[width], &state_[width * 2] };
    float* prev2[3] = { &state_[width * 3], &state_[width * 4], &state_[width * 5] };
    for (ptrdiff_t n = -kRadius + 1; n < height; n++) {
      const ptrdiff_t top = n - kRadius - 1;
      const ptrdiff_t bottom = n + kRadius - 1;
      const float* row_top = top >= 0 ? in.Row(static_cast<size_t>(top)) : nullptr;
      const float* row_bottom = bottom < height ? in.Row(static_cast<size_t>(bottom)) : nullptr;
      float* row_out = n >= 0 ? out->Row(static_cast<size_t>(n)) : nullptr;
      for (size_t x = 0; x < width; x++) {
        const float sum = (row_top ? row_top[x] : 0.0f) + (row_bottom ? row_bottom[x] : 0.0f);
        float y[3];
        for (int k = 0; k < 3; k++) {
          y[k] = kN2[k] * sum + (-(kD1[k] * prev[k][x]) - prev2[k][x]);
          prev2[k][x] = prev[k][x];
          prev[k][x] = y[k];
        }
        if (row_out)
          row_out[x] = y[0] + (y[1] + y[2]);
      }
    }
  }

  Plane temp_;
  vector<float> state_;
};

void Multiply(const Plane& a, const Plane& b, Plane* out) {
  out->Resize(a.width, a.height);
  for (size_t i = 0; i < a.data.size(); i++)
    out->data[i] = a.data[i] * b.data[i];
}

double Quartic(double x) {
  x *= x;
  x *= x;
  return x;
}

constexpr float kC2 = 0.0009f;
constexpr int kNumScales = 6;

// The 1-norm and 4-norm of the SSIM error map of one component.
void SsimMap(const Plane& m1, const Plane& m2, const Plane& s11, const Plane& s22, const Plane& s12, double* out) {
  const double one_per_pixels = 1.0 / static_cast<double>(m1.width * m1.height);
  double sum[2] = { 0.0, 0.0 };
  for (size_t i = 0; i < m1.data.size(); i++) {
    const float mu1 = m1.data[i];
    const float mu2 = m2.data[i];
    const float mu11 = mu1 * mu1;
    const float mu22 = mu2 * mu2;
    const float mu12 = mu1 * mu2;
    // No denominator in the luma term: unlike in the original SSIM, the values are perceptually uniform already.
    const float num_m = static_cast<float>(1.0 - (mu1 - mu2) * (mu1 - mu2));
    const float num_s = 2 * (s12.data[i] - mu12) + kC2;
    const float denom_s = (s11.data[i] - mu11) + (s22.data[i] - mu22) + kC2;
    // 1 - SSIM, so that it is an error and an L4 norm makes sense.
    double d = 1.0 - (num_m * num_s / denom_s);
    d = std::max(d, 0.0);
    sum[0] += d;
    sum[1] += Quartic(d);
  }
  out[0] = one_per_pixels * sum[0];
  out[1] = std::sqrt(std::sqrt(one_per_pixels * sum[1]));
}

// The 1-norm and 4-norm of the ringing (artifact) and blurring (detail lost) maps of one component.
void EdgeDiffMap(const Plane& img1, const Plane& mu1, const Plane& img2, const Plane& mu2, double* out) {
  const double one_per_pixels = 1.0 / static_cast<double>(img1.width * img1.height);
  double sum[4] = { 0.0, 0.0, 0.0, 0.0 };
  for (size_t i = 0; i < img1.data.size(); i++) {
    const double d1 = (1.0 + std::abs(img2.data[i] - mu2.data[i])) / (1.0 + std::abs(img1.data[i] - mu1.data[i])) - 1.0;
    // d1 > 0: the distorted image has an edge where the original is smooth (ringing, banding, blockiness).
    const double artifact = std::max(d1, 0.0);
    sum[0] += artifact;
    sum[1] += Quartic(artifact);
    // d1 < 0: the original has an edge where the distorted image is smooth (smoothing, blurring).
    const double detail_lost = std::max(-d1, 0.0);
    sum[2] += detail_lost;
    sum[3] += Quartic(detail_lost);
  }
  out[0] = one_per_pixels * sum[0];
  out[1] = std::sqrt(std::sqrt(one_per_pixels * sum[1]));
  out[2] = one_per_pixels * sum[2];
  out[3] = std::sqrt(std::sqrt(one_per_pixels * sum[3]));
}

struct ScaleResult {
  double avg_ssim[3 * 2];
  double avg_edgediff[3 * 4];
};

// Weights tuned by the authors on CID22, TID2013, KADID-10k and KonFiG-IQA: for each component, scale and norm, the
// SSIM, ringing and blurring sub-scores.
constexpr double kWeight[108] = {
  0.0,
  0.0007376606707406586,
  0.0,
  0.0,
  0.0007793481682867309,
  0.0,
  0.0,
  0.0004371155730107379,
  0.0,
  1.1041726426657346,
  0.00066284834129271,
  0.00015231632783718752,
  0.0,
  0.0016406437456599754,
  0.0,
  1.8422455520539298,
  11.441172603757666,
  0.0,
  0.0007989109436015163,
  0.000176816438078653,
  0.0,
  1.8787594979546387,
  10.94906990605142,
  0.0,
  0.0007289346991508072,
  0.9677937080626833,
  0.0,
  0.00014003424285435884,
  0.9981766977854967,
  0.00031949755934435053,
  0.0004550992113792063,
  0.0,
  0.0,
  0.0013648766163243398,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  7.466890328078848,
  0.0,
  17.445833984131262,
  0.0006235601634041466,
  0.0,
  0.0,
  6.683678146179332,
  0.00037724407979611296,
  1.027889937768264,
  225.20515300849274,
  0.0,
  0.0,
  19.213238186143016,
  0.0011401524586618361,
  0.001237755635509985,
  176.39317598450694,
  0.0,
  0.0,
  24.43300999870476,
  0.28520802612117757,
  0.0004485436923833408,
  0.0,
  0.0,
  0.0,
  34.77906344483772,
  44.835625328877896,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0008680556573291698,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0005313191874358747,
  0.0,
  0.00016533814161379112,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0,
  0.0004179171803251336,
  0.0017290828234722833,
  0.0,
  0.0020827005846636437,
  0.0,
  0.0,
  8.826982764996862,
  23.19243343998926,
  0.0,
  95.1080498811086,
  0.9863978034400682,
  0.9834382792465353,
  0.0012286405048278493,
  171.2667255897307,
  0.9807858872435379,
  0.0,
  0.0,
  0.0,
  0.0005130064588990679,
  0.0,
  0.00010854057858411537,
};

double FinalScore(const vector<ScaleResult>& scales) {
  double ssim = 0.0;
  size_t i = 0;
  for (size_t c = 0; c < 3; ++c) {
    for (size_t scale = 0; scale < scales.size(); ++scale) {
      for (size_t n = 0; n < 2; n++) {
        ssim += kWeight[i++] * std::abs(scales[scale].avg_ssim[c * 2 + n]);
        ssim += kWeight[i++] * std::abs(scales[scale].avg_edgediff[c * 4 + n]);
        ssim += kWeight[i++] * std::abs(scales[scale].avg_edgediff[c * 4 + n + 2]);
      }
    }
  }
  ssim = ssim * 0.9562382616834844;
  ssim = 2.326765642916932 * ssim - 0.020884521182843837 * ssim * ssim + 6.248496625763138e-05 * ssim * ssim * ssim;
  if (ssim > 0)
    return 100.0 - 10.0 * Pow(ssim, 0.6276336467831387);
  return 100.0;
}

}  // namespace

double Score(const uint8_t* original, const uint8_t* distorted, int width, int height, float background) {
  if (width < kMinSize || height < kMinSize)
    return -std::numeric_limits<double>::infinity();

  // Peak memory: linear RGB of both images (6 planes), their XYB (6), the next scale's linear RGB (1.5) and the work
  // planes of one component (7), which is under kBytesPerPixel.
  Image3 linear1, linear2, xyb1, xyb2;
  ToLinear(original, static_cast<size_t>(width), static_cast<size_t>(height), background, &linear1);
  ToLinear(distorted, static_cast<size_t>(width), static_cast<size_t>(height), background, &linear2);

  Blur blur;
  Plane mul, sigma1_sq, sigma2_sq, sigma12, mu1, mu2;
  vector<ScaleResult> scales;
  for (int scale = 0; scale < kNumScales; scale++) {
    // The reference checks the size of the previous scale, so the last scale computed can be below 8x8.
    if (scale > 0) {
      if (xyb1.width() < kMinSize || xyb1.height() < kMinSize)
        break;
      Image3 smaller;
      Downsample(linear1, &smaller);
      linear1 = std::move(smaller);
      Downsample(linear2, &smaller);
      linear2 = std::move(smaller);
    }
    ToPositiveXyb(linear1, &xyb1);
    ToPositiveXyb(linear2, &xyb2);

    ScaleResult result;
    for (int c = 0; c < 3; c++) {
      const Plane& img1 = xyb1.plane[c];
      const Plane& img2 = xyb2.plane[c];
      Multiply(img1, img1, &mul);
      blur(mul, &sigma1_sq);
      Multiply(img2, img2, &mul);
      blur(mul, &sigma2_sq);
      Multiply(img1, img2, &mul);
      blur(mul, &sigma12);
      blur(img1, &mu1);
      blur(img2, &mu2);
      SsimMap(mu1, mu2, sigma1_sq, sigma2_sq, sigma12, &result.avg_ssim[c * 2]);
      EdgeDiffMap(img1, mu1, img2, mu2, &result.avg_edgediff[c * 4]);
    }
    scales.push_back(result);
  }
  return FinalScore(scales);
}

}  // namespace ssimulacra2
