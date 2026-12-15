#ifndef FORMATS_ICNS_H_
#define FORMATS_ICNS_H_

#include "format.h"

// Apple Icon Image (.icns): "icns", a big-endian total length, then elements of a 4-byte type, a big-endian length
// (including the 8-byte element header) and data. Elements holding PNG (or a nested icns) are leanified; the others
// (JPEG 2000, legacy RLE/ARGB bitmaps and masks, metadata) are copied unchanged. A "TOC " element lists the type and
// length of every other element and is updated to the new lengths.
class Icns : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[4];
};

#endif  // FORMATS_ICNS_H_
