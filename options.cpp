#include "options.h"

#include <cctype>
#include <cstdio>
#include <sstream>

#include "fileio.h"
#include "version.h"

void SetOptions(const Options& options) {
  options_detail::current = options;
}

std::string Options::CacheTag(const std::filesystem::path& file_path) const {
  // Formats are partly chosen by file extension (HTML/JS/CSS, JSON, VCF, MIME).
  std::string ext = PathToUtf8(file_path.extension());
  for (auto& c : ext)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));

  char tolerance[32];
  // %.17g round-trips every double, unlike std::to_string which prints 1e-7 as "0.000000".
  snprintf(tolerance, sizeof(tolerance), "%.17g", json_lossy_tolerance);

  // The field names and order are kept from earlier versions, so existing library entries stay valid.
  std::ostringstream tag;
  tag << "v=" VERSION_STR << ";ext=" << ext << ";i=" << iterations << ";d=" << max_depth << ";fast=" << fast
      << ";png_lossy_transparent=" << lossy_transparent << ";keep_exif=" << jpeg.keep_exif
      << ";keep_icc=" << keep_icc_profile << ";jpeg_keep_all=" << jpeg.keep_all_metadata
      << ";jpeg_arithmetic=" << jpeg.force_arithmetic_coding << ";zip_deflate=" << zip.force_deflate
      << ";json_lossy=" << tolerance << ";keep_xmp=" << keep_xmp << ";keep_iptc=" << jpeg.keep_iptc
      << ";png_keep=";
  for (const auto& chunk : png.keep_chunks)
    tag << chunk << ',';
  tag << ";pdf_linearize=" << static_cast<int>(pdf.linearize) << ";pdf_embedded=" << pdf.process_embedded_files;
  // Only when given, so that the tags of the lossless modes stay as they were.
  if (webp.lossy_target > 0) {
    char target[32];
    snprintf(target, sizeof(target), "%.17g", webp.lossy_target);
    tag << ";webp_lossy=" << target;
  }
  if (jpeg.lossy_target > 0) {
    char target[32];
    snprintf(target, sizeof(target), "%.17g", jpeg.lossy_target);
    tag << ";jpeg_lossy=" << target;
  }
  if (svg.force_utf8)
    tag << ";svg_utf8=1";
  if (svg.skip_non_utf8)
    tag << ";svg_skip_non_utf8=1";
  return tag.str();
}
