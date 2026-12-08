#include "utils.h"

#ifdef _WIN32
#include <Windows.h>  // WideCharToMultiByte
#else
#include <iconv.h>  // convert UTF16 to UTF8 on non Windows
#include <cstdio>
#endif

using std::cout;
using std::endl;
using std::string;

// convert UNICODE string aka UTF16 string
// to multi byte string aka UTF8 string
void UTF16toMBS(const wchar_t* u, size_t srclen, char* mbs, size_t dstlen) {
  if (dstlen == 0)
    return;
  // Leave room for the terminator.
  size_t room = dstlen - 1;
#ifdef _WIN32
  int written = WideCharToMultiByte(CP_ACP, 0, u, static_cast<int>(srclen / 2), mbs, static_cast<int>(room), nullptr,
                                    nullptr);
  mbs[written > 0 ? written : 0] = 0;
#else
  char* out = mbs;
  // The data is little-endian; plain "UTF-16" without a BOM would be read as big-endian.
  iconv_t conv = iconv_open("UTF-8", "UTF-16LE");
  if (conv == (iconv_t)-1) {
    perror("iconv_open");
  } else {
    char* in = reinterpret_cast<char*>(const_cast<wchar_t*>(u));
    // A partial result (E2BIG when the name is truncated) is still usable.
    iconv(conv, &in, &srclen, &out, &room);
    iconv_close(conv);
  }
  *out = 0;
#endif  // _WIN32
}

std::mutex& OutputMutex() {
  static std::mutex mutex;
  return mutex;
}

void PrintFileName(const string& name, int depth) {
  std::string line;
  for (int i = 1; i < depth; i++)
    line += "-> ";
  line += name;
  std::lock_guard<std::mutex> lock(OutputMutex());
  cout << line << endl;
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
