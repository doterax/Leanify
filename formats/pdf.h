#ifndef FORMATS_PDF_H_
#define FORMATS_PDF_H_

#include <string>

#include "format.h"

// PDF: rewrites the file as one revision with a classic xref, recompresses Flate streams with zopfli and compresses
// unfiltered streams. Encrypted, signed, linearized (unless --pdf-linearize never) and any file whose structure isn't
// fully understood pass through unchanged. The result is re-read and compared object by object with the input before
// it is used.
class Pdf : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[5];

 private:
  // Builds the rewritten file in |out|. False (with the reason logged) if the file must pass through unchanged.
  bool Rewrite(std::string* out) const;
};

#endif  // FORMATS_PDF_H_
