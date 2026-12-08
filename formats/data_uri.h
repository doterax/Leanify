#ifndef FORMATS_DATA_URI_H_
#define FORMATS_DATA_URI_H_

#include "format.h"

// Leanifies the base64 images and WOFF fonts in "data:image/...;base64," and "data:font/woff;base64," (also
// application/font-woff, application/x-font-woff) URIs of an HTML, CSS or JS file.
class DataURI : public Format {
 public:
  // In single mode the whole buffer is one data URI (e.g. an XML attribute value), so it is not delimited by a quote.
  DataURI(void* p, size_t s, int depth = 1, bool single_mode = false) : Format(p, s, depth), single_mode_(single_mode) {}

  size_t Leanify(size_t size_leanified = 0) override;

 private:
  const bool single_mode_;
};

#endif  // FORMATS_DATA_URI_H_
