#include "utils.h"

#include "bytes.h"

using std::string;

namespace {

void AppendUtf8(uint32_t c, string* out) {
  if (c < 0x80) {
    *out += static_cast<char>(c);
  } else if (c < 0x800) {
    *out += static_cast<char>(0xC0 | (c >> 6));
    *out += static_cast<char>(0x80 | (c & 0x3F));
  } else if (c < 0x10000) {
    *out += static_cast<char>(0xE0 | (c >> 12));
    *out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    *out += static_cast<char>(0x80 | (c & 0x3F));
  } else {
    *out += static_cast<char>(0xF0 | (c >> 18));
    *out += static_cast<char>(0x80 | ((c >> 12) & 0x3F));
    *out += static_cast<char>(0x80 | ((c >> 6) & 0x3F));
    *out += static_cast<char>(0x80 | (c & 0x3F));
  }
}

}  // namespace

string Utf16LeToUtf8(const uint8_t* data, size_t size) {
  string out;
  const size_t units = size / 2;
  for (size_t i = 0; i < units; i++) {
    uint32_t c = ReadLE16(data + 2 * i);
    if (c == 0)
      break;
    if (c >= 0xD800 && c <= 0xDBFF && i + 1 < units) {
      const uint32_t low = ReadLE16(data + 2 * (i + 1));
      if (low >= 0xDC00 && low <= 0xDFFF) {
        c = 0x10000 + ((c - 0xD800) << 10) + (low - 0xDC00);
        i++;
      }
    }
    if (c >= 0xD800 && c <= 0xDFFF)
      c = 0xFFFD;  // unpaired surrogate
    AppendUtf8(c, &out);
  }
  return out;
}

// Shrink consecutive space, newline and tab in the given string to one space
// also removes preceding and trailing spaces
string ShrinkSpace(const char* str) {
  string out_str;
  while (*str) {
    if (*str == ' ' || *str == '\n' || *str == '\t') {
      do {
        str++;
      } while (*str == ' ' || *str == '\n' || *str == '\t');

      if (*str == 0)
        break;
      if (!out_str.empty())
        out_str += ' ';
    }
    out_str += *str++;
  }
  return out_str;
}
