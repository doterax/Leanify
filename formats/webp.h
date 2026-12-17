#ifndef FORMATS_WEBP_H_
#define FORMATS_WEBP_H_

#include "format.h"

// WebP image (RIFF container), lossless optimization: decoded pixels never change (with --lossy-transparent, only the
// hidden colors of fully transparent pixels in lossless images may).
//
// - Metadata: EXIF, XMP and ICC profiles are dropped unless kept by --keep-exif, --keep-xmp and --keep-icc; unknown
//   chunks are dropped. The VP8X flags follow; a still image left with nothing that needs the extended container is
//   rewritten in the simple one.
// - Lossless images (VP8L), also animation frames: re-encoded at maximum effort, keeping every pixel exactly, including
//   the colors of fully transparent pixels unless --lossy-transparent.
// - Alpha planes of lossy images (ALPH): re-encoded losslessly trying each prediction filter; dropped when fully opaque
//   in a still image. Lossy (VP8) image data is never re-encoded.
// - Fast mode (-f): metadata and container only.
//
// Every re-encoded image is decoded and compared with the original before it is used; a still image is decoded as a
// whole before and after. Anything malformed or unexpected is passed through unchanged.
class Webp : public Format {
 public:
  using Format::Format;

  size_t Leanify(size_t size_leanified = 0) override;

  // "RIFF" <size> "WEBP": the magic is not a plain prefix (WAV and AVI are RIFF too).
  static bool IsWebp(const void* data, size_t size);
};

#endif  // FORMATS_WEBP_H_
