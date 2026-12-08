#ifndef FORMATS_IN_PLACE_REWRITER_H_
#define FORMATS_IN_PLACE_REWRITER_H_

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <cstring>

// Rewrites a buffer front to back under the Format contract: the output starts |size_leanified| bytes before the
// input and is never longer than what has been read, so it can be written in place. Parts that stay the same are
// copied (moved down by the space saved so far); regions are replaced by whatever a callback writes for them. This
// keeps the read/write cursor arithmetic in one place instead of in every format.
class InPlaceRewriter {
 public:
  InPlaceRewriter(uint8_t* data, size_t size, size_t size_leanified)
      : read_(data), write_(data - size_leanified), out_begin_(data - size_leanified), end_(data + size) {}

  // The next byte not yet consumed, and the end of the input.
  uint8_t* read() const { return read_; }
  uint8_t* end() const { return end_; }
  bool done() const { return read_ >= end_; }

  // Copies the input up to |pos| (clamped to the end) unchanged.
  void CopyTo(uint8_t* pos) {
    if (pos > end_)
      pos = end_;
    if (pos <= read_)
      return;
    memmove(write_, read_, pos - read_);
    write_ += pos - read_;
    read_ = pos;
  }

  void CopyRest() { CopyTo(end_); }

  // Replaces the input from read() up to |region_end| with the output of |leanify|, called as
  // leanify(region, region_size, size_leanified) like Format::Leanify: it writes its result to
  // region - size_leanified and returns the result's size, which must not exceed region_size.
  template <typename Leanify>
  void Replace(uint8_t* region_end, Leanify&& leanify) {
    assert(region_end >= read_ && region_end <= end_);
    size_t region_size = region_end - read_;
    size_t new_size = leanify(read_, region_size, static_cast<size_t>(read_ - write_));
    assert(new_size <= region_size);
    write_ += new_size;
    read_ = region_end;
  }

  // Size of the output written so far.
  size_t written() const { return write_ - out_begin_; }

 private:
  uint8_t* read_;
  uint8_t* write_;
  uint8_t* const out_begin_;
  uint8_t* const end_;
};

#endif  // FORMATS_IN_PLACE_REWRITER_H_
