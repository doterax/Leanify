#ifndef FORMATS_ZIP_H_
#define FORMATS_ZIP_H_

#include <zopfli/deflate.h>

#include "format.h"
#include "../options.h"


class Zip : public Format {
 public:
  Zip(void* p, size_t s, int depth = 1) : Format(p, s, depth) {
    ZopfliInitOptions(&zopfli_options_);
    zopfli_options_.numiterations = GetOptions().iterations;
  }

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[4];

 private:
  ZopfliOptions zopfli_options_;
};

#endif  // FORMATS_ZIP_H_
