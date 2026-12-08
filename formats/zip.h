#ifndef FORMATS_ZIP_H_
#define FORMATS_ZIP_H_

#include "format.h"
#include "../options.h"


class Zip : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[4];
};

#endif  // FORMATS_ZIP_H_
