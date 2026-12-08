#ifndef UTILS_H_
#define UTILS_H_

#include <cstddef>
#include <cstdint>
#include <string>

#ifdef _MSC_VER
#define PACK(...) __pragma(pack(push, 1)) __VA_ARGS__ __pragma(pack(pop))
#elif defined __GNUC__
#define PACK(...) __VA_ARGS__ __attribute__((__packed__))
#endif

// Convert |srclen| bytes of UTF-16LE text to a NUL-terminated multi byte string in |mbs| (|dstlen| bytes including the
// terminator). The result is truncated if it does not fit.
void UTF16toMBS(const wchar_t* u, size_t srclen, char* mbs, size_t dstlen);

std::string ShrinkSpace(const char* value);

// Divide |x| by |y| and round up to the nearest integer.
constexpr uint64_t DivRoundUp(uint64_t x, uint64_t y) {
  return (x + y - 1) / y;
}
// Round |x| up to be a multiple of |y|.
constexpr uint64_t RoundUp(uint64_t x, uint64_t y) {
  return DivRoundUp(x, y) * y;
}
#endif  // UTILS_H_
