#include "vcf.h"
#include "in_place_rewriter.h"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#include "base64.h"
#include "../log.h"
#include "../options.h"

using std::string;
using std::vector;

size_t Vcf::Leanify(size_t size_leanified /*= 0*/) {
  const string magic = "\nPHOTO;";
  const vector<string> base64_sign = { "ENCODING=BASE64", "ENCODING=b" };

  InPlaceRewriter out(fp_, size_, size_leanified);
  while (!out.done()) {
    uint8_t* found = std::search(out.read(), out.end(), magic.begin(), magic.end());
    if (found == out.end()) {
      out.CopyRest();
      break;
    }
    uint8_t* photo_magic = found + 1;  // skip the newline
    // Just after "PHOTO;", where the parameters start. At most out.end().
    uint8_t* const params = found + magic.size();

    uint8_t* line_end = std::find(params, out.end(), '\n');

    // Check if current line contains any of the |base64_sign|.
    if (!std::any_of(base64_sign.begin(), base64_sign.end(), [&](const string& s) {
          return std::search(params, line_end, s.begin(), s.end()) < line_end;
        })) {
      // Not base64 encoded, skipping
      out.CopyTo(line_end);
      continue;
    }

    // The value starts after the ':' that ends the property name and parameters.
    uint8_t* colon = std::find(params, line_end, ':');
    if (colon == line_end) {
      out.CopyTo(line_end);
      continue;
    }
    uint8_t* start = colon + 1;
    out.CopyTo(start);

    // Find the first line that doesn't start with a space or tab.
    // https://tools.ietf.org/html/rfc6350#section-3.2
    uint8_t* end = std::find(start, out.end(), '\n');
    while (end + 1 < out.end() && (end[1] == ' ' || end[1] == '\t')) {
      end = std::find(end + 1, out.end(), '\n');
    }
    if (end >= out.end()) {
      out.CopyRest();
      break;
    }

    // Don't remove this \r
    if (*(end - 1) == '\r')
      end--;

    if (GetOptions().verbose) {
      VerbosePrint(string(reinterpret_cast<char*>(photo_magic), std::min(start + 12, end) - photo_magic),
                   "... found at offset 0x", std::hex, photo_magic - fp_);
    }
    out.Replace(end, [this](uint8_t* p, size_t n, size_t shift) { return Base64(p, n, depth_).Leanify(shift); });
  }
  fp_ -= size_leanified;
  size_ = out.written();
  return size_;
}
