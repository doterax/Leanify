#ifndef OPTIONS_H_
#define OPTIONS_H_

#include <filesystem>
#include <string>
#include <vector>

// Every setting that affects how files are processed. main() fills one instance from the command line and installs it
// with SetOptions() before any file is processed; after that it is only read, also from worker threads, so it needs
// no locking.
struct Options {
  // Fast mode: no recompression.
  bool fast = false;
  bool verbose = false;
  // Distribute files over all CPUs.
  bool parallel = false;
  // Iterations of zopfli.
  int iterations = 15;
  // A normal file is depth 1, a file inside a zip that is inside another zip is depth 3. Deep enough for any real
  // nesting, shallow enough to stop self-containing archives (zip quines).
  int max_depth = 32;
  // Keep ICC profiles (JPEG and PNG).
  bool keep_icc_profile = false;
  // Keep XMP metadata (JPEG APP1 XMP segments, PNG iTXt chunk "XML:com.adobe.xmp").
  bool keep_xmp = false;
  // Allow changing the hidden RGB values of fully transparent pixels (PNG, WebP lossless). Invisible, but it matters
  // for textures that are filtered, mipmapped or premultiplied, so it is off by default.
  bool lossy_transparent = false;

  struct Jpeg {
    // Keep Exif: JPEG APP1 segments (Exif and XMP alike), PNG eXIf chunk.
    bool keep_exif = false;
    // Keep IPTC (APP13 "Photoshop 3.0" segments).
    bool keep_iptc = false;
    bool keep_all_metadata = false;
    bool force_arithmetic_coding = false;
    // Lossy JPEG: the SSIMULACRA2 score (0..100] that a JPEG re-encoded with jpegli must keep against the input as it
    // is decoded. 0 = off.
    double lossy_target = 0.0;
  } jpeg;

  struct Png {
    // Ancillary chunk types to keep besides the ones always kept (e.g. "pHYs", "tEXt"), sorted, without duplicates.
    std::vector<std::string> keep_chunks;
  } png;

  struct Webp {
    // Lossy WebP: the SSIMULACRA2 score (0..100] that lossless still images re-encoded as lossy must reach. 0 = off.
    double lossy_target = 0.0;
  } webp;

  struct Zip {
    // Try deflate even for entries that were stored uncompressed.
    bool force_deflate = false;
  } zip;

  struct Pdf {
    // Linearized ("fast web view") output. kKeep: linearized input stays linearized. kNever: never linearized.
    // kAlways: every rewritten file is linearized (one that can't be is rewritten without, unless it was linearized).
    enum class Linearize { kKeep, kNever, kAlways } linearize = Linearize::kKeep;
    // Run embedded files (attachments) through Leanify, updating their /Params /Size and /CheckSum.
    bool process_embedded_files = true;
  } pdf;

  struct Svg {
    // Convert SVG files in UTF-16, UTF-32 or ISO-8859-1 to UTF-8 (by default they keep their encoding).
    bool force_utf8 = false;
    // Leave SVG files that are not in UTF-8 unchanged.
    bool skip_non_utf8 = false;
  } svg;

  // JSON lossy optimisation tolerance (relative). 0 = lossless: comments and whitespace only. > 0 = numbers are also
  // shortened within this relative tolerance.
  double json_lossy_tolerance = 0.0;

  // Key part for the library cache. Everything that can change the output for a given input must be in it, otherwise
  // a result produced with other options (or by another version) would be reused: when adding an output-affecting
  // option above, add it here too. The file extension is included because some formats are chosen by it.
  std::string CacheTag(const std::filesystem::path& file_path) const;
};

namespace options_detail {
inline Options current;
}  // namespace options_detail

// The options in effect. Inline so that reading an option in a loop costs nothing.
inline const Options& GetOptions() {
  return options_detail::current;
}

// Installs |options|. Call only before files are processed.
void SetOptions(const Options& options);

#endif  // OPTIONS_H_
