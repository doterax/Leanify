#ifndef FORMATS_JPEG_H_
#define FORMATS_JPEG_H_

#include "format.h"
#include "../options.h"


class Jpeg : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[3];
};

#endif  // FORMATS_JPEG_H_
