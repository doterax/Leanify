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

// Decodes |size| bytes of UTF-16LE text (names stored in files) as UTF-8, the encoding of every string Leanify prints
// or passes around. Stops at a NUL; unpaired surrogates become U+FFFD.
std::string Utf16LeToUtf8(const uint8_t* data, size_t size);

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
