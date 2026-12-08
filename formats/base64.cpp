#include "base64.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

#include "../leanify.h"
#include "../utils.h"

namespace {

int Base64Decode(const uint8_t* in, size_t in_len, uint8_t* out, size_t* out_len) {
  static const uint8_t d[] = {
    66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 64, 66, 66, 64, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
    66, 66, 66, 64, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 62, 66, 66, 66, 63, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61,
    66, 66, 66, 65, 66, 66, 66, 0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21,
    22, 23, 24, 25, 66, 66, 66, 66, 66, 66, 26, 27, 28, 29, 30, 31, 32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44,
    45, 46, 47, 48, 49, 50, 51, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
    66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
    66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
    66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66,
    66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66, 66
  };

  uint32_t buf = 1;
  size_t len = 0;

  for (size_t i = 0; i < in_len; i++) {
    uint8_t c = d[in[i]];

    switch (c) {
      case 66:
        return 2;  // invalid input, return error
      case 65:
        i = in_len;  // pad character, end of data
        // Fall through.
      case 64:
        continue;  // skip whitespace
      default:
        buf = buf << 6 | c;

        // If the buffer is full, split it into bytes
        if (buf & 0x1000000) {
          if ((len += 3) > *out_len)
            return 1;
          *out++ = buf >> 16;
          *out++ = buf >> 8;
          *out++ = buf;
          buf = 1;
        }
    }
  }

  if (buf & 0x40000) {
    if ((len += 2) > *out_len)
      return 1;
    *out++ = buf >> 10;
    *out = buf >> 2;
  } else if (buf & 0x1000) {
    if (++len > *out_len)
      return 1;
    *out = buf >> 4;
  }

  *out_len = len;
  return 0;
}

size_t Base64Encode(const uint8_t* in, size_t in_len, uint8_t* out) {
  static const char base64chars[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  size_t resultIndex = 0;

  // increment over the length of the string, three characters at a time
  for (size_t x = 0; x < in_len; x += 3) {
    // these three 8-bit (ASCII) characters become one 24-bit number
    uint32_t n = in[x] << 16;

    if ((x + 2) < in_len) {
      n += (in[x + 1] << 8) + in[x + 2];
    } else if ((x + 1) < in_len) {
      n += in[x + 1] << 8;
    }

    // if we have one byte available, then its encoding is spread out over two characters
    out[resultIndex++] = base64chars[(n >> 18) & 63];
    out[resultIndex++] = base64chars[(n >> 12) & 63];

    if ((x + 2) < in_len) {
      out[resultIndex++] = base64chars[(n >> 6) & 63];
      out[resultIndex++] = base64chars[n & 63];
    } else {
      if ((x + 1) < in_len) {
        out[resultIndex++] = base64chars[(n >> 6) & 63];
      } else {
        out[resultIndex++] = '=';
      }
      out[resultIndex++] = '=';
    }
  }
  return resultIndex;
}

}  // namespace

namespace {

bool IsBase64Space(uint8_t c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

// How the original text was laid out, so that the re-encoded text can follow the same layout. Line lengths matter:
// MIME requires lines of at most 76 characters (and SMTP at most 998), vCard folds lines at 75 octets.
struct Layout {
  std::string leading, trailing;  // whitespace around the encoded data, kept verbatim
  bool padded = true;             // '=' padding present
  size_t first_line = 0;          // characters on the first line; 0 = no line breaks
  size_t line = 0;                // characters on the following lines
  std::string eol = "\n";         // line terminator
  std::string continuation;       // whitespace starting each following line (vCard folding)
};

Layout DetectLayout(const uint8_t* p, size_t size) {
  Layout layout;
  const uint8_t* end = p + size;
  const uint8_t* first = p;
  while (first < end && IsBase64Space(*first))
    first++;
  const uint8_t* last = end;
  while (last > first && IsBase64Space(last[-1]))
    last--;
  layout.leading.assign(p, first);
  layout.trailing.assign(last, end);
  layout.padded = std::find(first, last, '=') != last;

  const uint8_t* nl = std::find(first, last, '\n');
  if (nl == last)
    return layout;
  for (const uint8_t* q = first; q < nl; q++)
    layout.first_line += !IsBase64Space(*q);
  layout.eol = (nl > first && nl[-1] == '\r') ? "\r\n" : "\n";
  const uint8_t* q = nl + 1;
  while (q < last && (*q == ' ' || *q == '\t'))
    layout.continuation += static_cast<char>(*q++);
  for (; q < last && *q != '\n'; q++)
    layout.line += !IsBase64Space(*q);
  if (layout.first_line == 0 || layout.line == 0)
    layout.first_line = layout.line = 0;
  return layout;
}

std::string ApplyLayout(const std::string& encoded, const Layout& layout) {
  std::string out = layout.leading;
  if (layout.first_line == 0 || encoded.size() <= layout.first_line) {
    out += encoded;
  } else {
    out.append(encoded, 0, layout.first_line);
    for (size_t pos = layout.first_line; pos < encoded.size(); pos += layout.line) {
      out += layout.eol;
      out += layout.continuation;
      out.append(encoded, pos, layout.line);
    }
  }
  out += layout.trailing;
  return out;
}

}  // namespace

size_t Base64::Leanify(size_t size_leanified /*= 0*/) {
  if (size_ == 0) {
    fp_ -= size_leanified;
    return 0;
  }

  // 4 base64 character contains information of 3 bytes
  size_t binary_len = size_ * 3 / 4;
  std::vector<uint8_t> binary_data(binary_len);

  if (Base64Decode(fp_, size_, binary_data.data(), &binary_len)) {
    std::cerr << "Base64 decode error." << std::endl;
    return Format::Leanify(size_leanified);
  }

  // Leanify embedded file
  const size_t decoded_len = binary_len;
  binary_len = LeanifyFile(binary_data.data(), binary_len, 0, "", depth_ + 1);
  if (binary_len >= decoded_len) {
    // Nothing gained: keep the original text exactly as it was.
    return Format::Leanify(size_leanified);
  }

  // encode back, in the original layout
  const Layout layout = DetectLayout(fp_, size_);
  std::string encoded(DivRoundUp(binary_len, 3) * 4, '\0');
  encoded.resize(Base64Encode(binary_data.data(), binary_len, reinterpret_cast<uint8_t*>(&encoded[0])));
  if (!layout.padded) {
    while (!encoded.empty() && encoded.back() == '=')
      encoded.pop_back();
  }
  const std::string out = ApplyLayout(encoded, layout);
  if (out.size() >= size_)
    return Format::Leanify(size_leanified);

  fp_ -= size_leanified;
  memcpy(fp_, out.data(), out.size());
  size_ = out.size();
  return size_;
}
