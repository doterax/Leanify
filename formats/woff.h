#ifndef FORMATS_WOFF_H_
#define FORMATS_WOFF_H_

#include "format.h"

// WOFF 1.0 web font: an sfnt (TrueType/OpenType) whose tables are each stored or zlib-compressed. Every compressed
// table and the extended metadata block are recompressed with zopfli, stored tables are compressed when that makes
// them smaller, and the private data block is copied unchanged.
class Woff : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[4];
};

#endif  // FORMATS_WOFF_H_
