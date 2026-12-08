#include "gz.h"

#include <cstdint>
#include <cstring>
#include <iostream>

#include <zopfli/deflate.h>
#include <zopflipng/lodepng/lodepng.h>

#include "../leanify.h"
#include "../utils.h"
#include "../options.h"

using std::cerr;
using std::endl;
using std::string;

// ID1 ID2 CM
// CM = 8 is deflate
const uint8_t Gz::header_magic[] = { 0x1F, 0x8B, 0x08 };

namespace {

constexpr size_t kFixedHeaderSize = 10;
constexpr size_t kTrailerSize = 8;  // CRC32 + ISIZE

uint32_t ReadLE32(const uint8_t* p) {
  return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

void WriteLE32(uint8_t* p, uint32_t v) {
  p[0] = static_cast<uint8_t>(v);
  p[1] = static_cast<uint8_t>(v >> 8);
  p[2] = static_cast<uint8_t>(v >> 16);
  p[3] = static_cast<uint8_t>(v >> 24);
}

}  // namespace

size_t Gz::Leanify(size_t size_leanified /*= 0*/) {
  // written according to this specification
  // http://www.gzip.org/zlib/rfc-gzip.html

  if (size_ <= kFixedHeaderSize + kTrailerSize) {
    cerr << "Not a valid GZ file." << endl;
    return Format::Leanify(size_leanified);
  }

  // Parse the optional header fields read-only first, so that a malformed header leaves the file untouched.
  const uint8_t flags = fp_[3];
  const uint8_t* p = fp_ + kFixedHeaderSize;
  const uint8_t* const data_end = fp_ + size_ - kTrailerSize;
  string filename;
  bool valid = true;

  // FEXTRA
  if (valid && (flags & (1 << 2))) {
    if (data_end - p < 2) {
      valid = false;
    } else {
      size_t xlen = p[0] | (p[1] << 8);
      valid = static_cast<size_t>(data_end - p) >= 2 + xlen;
      p += valid ? 2 + xlen : 0;
    }
  }
  // FNAME, FCOMMENT: zero-terminated strings
  for (int bit : { 3, 4 }) {
    if (valid && (flags & (1 << bit))) {
      const void* nul = memchr(p, 0, data_end - p);
      if (!nul) {
        valid = false;
        break;
      }
      if (bit == 3)
        filename.assign(reinterpret_cast<const char*>(p));
      p = static_cast<const uint8_t*>(nul) + 1;
    }
  }
  // FHCRC
  if (valid && (flags & (1 << 1))) {
    valid = data_end - p >= 2;
    p += valid ? 2 : 0;
  }
  // There must be some deflate data before the trailer.
  if (!valid || p >= data_end) {
    cerr << "Not a valid GZ file." << endl;
    return Format::Leanify(size_leanified);
  }

  if (!filename.empty())
    PrintFileName(filename, depth_ + 1);

  uint8_t* p_read = fp_ + (p - fp_);
  const size_t original_size = data_end - p_read;

  // Write the fixed header with all optional sections removed.
  memmove(fp_ - size_leanified, fp_, kFixedHeaderSize);
  uint8_t* p_write = fp_ - size_leanified + kFixedHeaderSize;
  // FLG: no optional sections
  *(p_write - kFixedHeaderSize + 3) = 0;
  // XFL: maximum compression
  *(p_write - 2) = 2;

  if (GetOptions().fast) {
    memmove(p_write, p_read, original_size + kTrailerSize);
    fp_ -= size_leanified;
    size_ = p_write + original_size + kTrailerSize - fp_;
    return size_;
  }

  uint32_t uncompressed_size = ReadLE32(data_end + 4);
  uint32_t crc = ReadLE32(data_end);

  size_t actual_uncompressed_size = 0;
  uint8_t* buffer = nullptr;
  if (!Inflate(p_read, original_size, /*zlib=*/false, &buffer, &actual_uncompressed_size) ||
      actual_uncompressed_size != uncompressed_size || crc != lodepng_crc32(buffer, uncompressed_size)) {
    cerr << "GZ corrupted!" << endl;
    free(buffer);
    memmove(p_write, p_read, original_size + kTrailerSize);
    fp_ -= size_leanified;
    size_ = p_write + original_size + kTrailerSize - fp_;
    return size_;
  }

  uncompressed_size = LeanifyFile(buffer, uncompressed_size, 0, filename, depth_ + 1);

  ZopfliOptions options;
  ZopfliInitOptions(&options);
  options.numiterations = GetOptions().iterations;

  uint8_t bp = 0, *out = nullptr;
  size_t outsize = 0;
  ZopfliDeflate(&options, 2, 1, buffer, uncompressed_size, &bp, &out, &outsize);

  if (outsize < original_size) {
    memcpy(p_write, out, outsize);
    p_write += outsize;
    WriteLE32(p_write, lodepng_crc32(buffer, uncompressed_size));
    WriteLE32(p_write + 4, uncompressed_size);
  } else {
    memmove(p_write, p_read, original_size + kTrailerSize);
    p_write += original_size;
  }
  free(buffer);
  free(out);
  fp_ -= size_leanified;
  size_ = p_write + kTrailerSize - fp_;
  return size_;
}
