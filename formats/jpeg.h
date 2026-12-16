#ifndef FORMATS_JPEG_H_
#define FORMATS_JPEG_H_

#include "format.h"
#include "../options.h"

#include <cstddef>
#include <cstdint>
#include <vector>


class Jpeg : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  static const uint8_t header_magic[3];
};

// For JPEG data embedded in another file (PDF /DCTDecode streams): re-encodes only the entropy-coded data (optimized
// Huffman tables; progressive if |allow_progressive|, arithmetic only if the input is), keeping every APPn and COM
// segment byte for byte and in order, and adding no JFIF or Adobe marker of its own. False (|out| untouched) if the
// data can't be read, holds MPF images or data after EOI, or the result isn't smaller.
bool RecompressJpegKeepMarkers(const uint8_t* data, size_t size, bool allow_progressive, std::vector<uint8_t>* out);

// Whether two JPEG streams hold the same image: frame parameters, quantization tables, DCT coefficients and APPn / COM
// segments. False if either can't be read.
bool SameJpegContent(const uint8_t* a, size_t a_size, const uint8_t* b, size_t b_size);

#endif  // FORMATS_JPEG_H_
