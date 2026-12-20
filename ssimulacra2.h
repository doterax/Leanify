#ifndef SSIMULACRA2_H_
#define SSIMULACRA2_H_

#include <cstddef>
#include <cstdint>

// SSIMULACRA 2, the perceptual image quality metric of the JPEG XL project, ported from libjxl's
// tools/ssimulacra2.cc. Scores: 100 for identical images, about 90 visually lossless, 70 high quality, 50 medium
// quality; very distorted images score below 0.
//
// Unlike the reference, the result is deterministic: the same inputs give the same score, bit for bit, on every OS,
// CPU and compiler. The port uses scalar code only and its own exp, log and cube root instead of the C library's.
namespace ssimulacra2 {

// Images smaller than this in either dimension cannot be scored.
constexpr int kMinSize = 8;

// The most memory Score() allocates, per pixel of the image.
constexpr uint64_t kBytesPerPixel = 64;

// The score of |distorted| against |original|. Both are |width| x |height| 8-bit sRGB RGBA images, rows packed, alpha
// not premultiplied. Pixels that are not opaque are blended over the gray |background| (0 black .. 1 white, in sRGB
// encoding) first, as the reference does with its default background of 0.5. Returns -infinity if the image is too
// small.
double Score(const uint8_t* original, const uint8_t* distorted, int width, int height, float background = 0.5f);

}  // namespace ssimulacra2

#endif  // SSIMULACRA2_H_
