#ifndef FORMATS_PNG_H_
#define FORMATS_PNG_H_

#include "format.h"
#include "../options.h"


class Png : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[8];
};

#endif  // FORMATS_PNG_H_
