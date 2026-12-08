#ifndef FORMATS_FORMAT_H_
#define FORMATS_FORMAT_H_

#include <cstddef>
#include <cstdint>
#include <cstring>  // memmove
#include <vector>

#include "../options.h"

// A file format that can be leanified in place.
//
// Leanify(size_leanified) writes the result starting |size_leanified| bytes before the input (fp_), so that a
// container can compact its contents without copies, and returns the result's size, which is never larger than the
// input. Output and input overlap: anything not yet read may already have been overwritten, so a format reads each
// part of the input before writing over it.
//
// Post-state: only the returned size and the bytes at fp_ - size_leanified are defined afterwards. Leanify is called
// once per object and the object is then discarded; formats may leave fp_ and size_ pointing anywhere.
//
// Malformed input: a format validates what it is about to rewrite before writing, and when that fails it passes the
// data through unchanged with Format::Leanify. Some formats still notice corruption only once writing has begun (a
// PNG chunk running past the end of the file, a ZIP entry larger than the archive, an RDB entry outside the file);
// they then copy the rest unchanged, so the result is valid bytes, but it is not the original: what was already
// rewritten stays rewritten.
//
// Formats normally recurse through LeanifyFile(..., depth_ + 1), which detects the embedded format and stops at
// max_depth. A format may construct another one directly only for data at its own depth (Dwf is a Zip; a data URI's
// payload is Base64) or for a format that never recurses (Ico's Png).
class Format {
 public:
  explicit Format(std::vector<uint8_t>& data) : fp_(data.data()), size_(data.size()) {}
  Format(void* p, size_t s, int depth = 1) : fp_(static_cast<uint8_t*>(p)), size_(s), depth_(depth) {}

  virtual ~Format() = default;

  // Disallow copy and assign.
  Format(const Format&) = delete;
  Format& operator=(const Format&) = delete;

  virtual size_t Leanify(size_t size_leanified = 0) {
    if (size_leanified) {
      memmove(fp_ - size_leanified, fp_, size_);
      fp_ -= size_leanified;
    }

    return size_;
  }

 protected:
  // Whether embedded files may be leanified: they would be one level deeper than this one.
  bool CanRecurse() const { return depth_ < GetOptions().max_depth; }

  // pointer to the file content
  uint8_t* fp_;
  // size of the file
  size_t size_;
  // current recursion depth for nested format processing
  int depth_ = 1;
};

#endif  // FORMATS_FORMAT_H_
