#include "mime.h"
#include "in_place_rewriter.h"

#include <algorithm>
#include <cctype>
#include <iostream>
#include <string>

#include "base64.h"
#include "../log.h"
#include "../options.h"

using std::string;

size_t Mime::Leanify(size_t size_leanified /*= 0*/) {
  const string magic = "Content-Transfer-Encoding: base64";
  const string double_crlf = "\r\n\r\n";
  const string dash_boundary = "\r\n--";

  InPlaceRewriter out(fp_, size_, size_leanified);
  while (!out.done()) {
    // Case insensitive search
    uint8_t* encoding_magic = std::search(out.read(), out.end(), magic.begin(), magic.end(),
                                          [](char a, char b) { return toupper(a) == toupper(b); });
    if (encoding_magic >= out.end()) {
      out.CopyRest();
      break;
    }

    // The body starts after the blank line that ends the part's headers.
    uint8_t* blank_line = std::search(encoding_magic + magic.size(), out.end(), double_crlf.begin(), double_crlf.end());
    uint8_t* start = blank_line == out.end() ? out.end() : blank_line + double_crlf.size();
    out.CopyTo(start);
    if (out.done())
      break;

    uint8_t* end = std::search(out.read(), out.end(), dash_boundary.begin(), dash_boundary.end());
    if (end >= out.end()) {
      out.CopyRest();
      break;
    }

    VerbosePrint(string(reinterpret_cast<char*>(start), std::min(start + 8, end) - start), "... found at offset 0x",
                 std::hex, start - fp_);
    out.Replace(end, [this](uint8_t* p, size_t n, size_t shift) { return Base64(p, n, depth_).Leanify(shift); });
  }
  fp_ -= size_leanified;
  size_ = out.written();
  return size_;
}
