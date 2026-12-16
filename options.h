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

  struct Jpeg {
    // Keep Exif: JPEG APP1 segments (Exif and XMP alike), PNG eXIf chunk.
    bool keep_exif = false;
    // Keep IPTC (APP13 "Photoshop 3.0" segments).
    bool keep_iptc = false;
    bool keep_all_metadata = false;
    bool force_arithmetic_coding = false;
  } jpeg;

  struct Png {
    // Allow altering hidden colors of fully transparent pixels.
    bool lossy_transparent = true;
    // Ancillary chunk types to keep besides the ones always kept (e.g. "pHYs", "tEXt"), sorted, without duplicates.
    std::vector<std::string> keep_chunks;
  } png;

  struct Zip {
    // Try deflate even for entries that were stored uncompressed.
    bool force_deflate = false;
  } zip;

  struct Pdf {
    // Linearized ("fast web view") input. kKeep: pass it through unchanged (re-linearizing is not implemented yet).
    // kNever: rewrite it without linearization.
    enum class Linearize { kKeep, kNever } linearize = Linearize::kKeep;
  } pdf;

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
