#include "data_uri.h"
#include "in_place_rewriter.h"

#include <algorithm>
#include <iostream>
#include <string>

#include "base64.h"
#include "../log.h"
#include "../options.h"

using std::string;

size_t DataURI::Leanify(size_t size_leanified /*= 0*/) {
  const string magic = "data:";
  // Media types whose payload Leanify can optimize (images, WOFF fonts).
  const string media_types[] = { "image/", "font/woff", "application/font-woff", "application/x-font-woff" };
  const string base64_sign = ";base64,";
  const string quote = "'\")";
  const size_t kMaxSearchGap = 64;

  InPlaceRewriter out(fp_, size_, size_leanified);
  while (!out.done()) {
    uint8_t* data_magic = std::search(out.read(), out.end(), magic.begin(), magic.end());
    if (data_magic >= out.end()) {
      out.CopyRest();
      break;
    }
    const uint8_t* type = data_magic + magic.size();
    const bool known_type = std::any_of(std::begin(media_types), std::end(media_types), [&](const string& t) {
      return static_cast<size_t>(out.end() - type) >= t.size() && std::equal(t.begin(), t.end(), type);
    });
    if (!known_type) {
      out.CopyTo(data_magic + magic.size());
      continue;
    }

    uint8_t* search_end = std::min(data_magic + magic.size() + kMaxSearchGap + base64_sign.size(), out.end());
    uint8_t* sign = std::search(data_magic + magic.size(), search_end, base64_sign.begin(), base64_sign.end());
    if (sign == search_end) {
      // Not base64 encoded (e.g. a URL-encoded SVG): copy up to the end of the search window and go on.
      out.CopyTo(search_end);
      continue;
    }
    uint8_t* start = sign + base64_sign.size();
    out.CopyTo(start);

    uint8_t* end = out.end();
    if (!single_mode_) {
      end = std::find_first_of(start, out.end(), quote.begin(), quote.end());
      if (end >= out.end()) {
        out.CopyRest();
        break;
      }
    }

    if (GetOptions().verbose) {
      const string found = string(reinterpret_cast<char*>(data_magic), std::min(start + 8, end) - data_magic);
      if (single_mode_)
        VerbosePrint(found, "... found");
      else
        VerbosePrint(found, "... found at offset 0x", std::hex, data_magic - fp_);
    }
    out.Replace(end, [this](uint8_t* p, size_t n, size_t shift) { return Base64(p, n, depth_).Leanify(shift); });
  }
  fp_ -= size_leanified;
  size_ = out.written();
  return size_;
}
