#ifndef LEANIFY_H_
#define LEANIFY_H_

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>

#include "options.h"


size_t LeanifyFile(void* file_pointer, size_t file_size, size_t size_leanified = 0,
                   const std::string& filename = "", int depth = 1);

// Recompresses the zlib stream at |src| with zopfli and writes the result (or the original, if not smaller) to
// src - size_leanified. Returns the new length.
size_t ZlibRecompress(uint8_t* src, size_t src_len, size_t size_leanified = 0);

struct FreeDeleter {
  void operator()(void* p) const noexcept { free(p); }
};

// A buffer allocated with malloc (by zopfli, lodepng or mozjpeg), freed automatically, with its size.
struct MallocBuffer {
  std::unique_ptr<uint8_t[], FreeDeleter> data;
  size_t size = 0;

  uint8_t* get() const { return data.get(); }
};

// Decompress a raw deflate stream (zlib == false) or a zlib stream (zlib == true), charged against the decompression
// budget of the top-level file being processed. Returns false (and leaves |out| empty) on corrupt data or when the
// budget is exhausted, which protects against zip bombs and self-containing archives.
bool Inflate(const uint8_t* src, size_t src_len, bool zlib, MallocBuffer* out);

// Charge |size| decompressed bytes to the budget (for decoders other than Inflate). Returns false if it is exhausted.
bool ReserveDecompressBudget(uint64_t size);

// Gives the calling thread the decompression budget for one top-level file of |file_size| bytes, for as long as the
// scope lives (the previous budget is restored afterwards). Whoever calls LeanifyFile for a whole file creates one.
// |times| multiplies it: a format that checks its result decodes again what it already decoded within the file's
// budget, once for the input and once for the output, and gives that check a budget of its own, twice as large.
class DecompressBudgetScope {
 public:
  explicit DecompressBudgetScope(size_t file_size, uint64_t times = 1);
  ~DecompressBudgetScope();
  DecompressBudgetScope(const DecompressBudgetScope&) = delete;
  DecompressBudgetScope& operator=(const DecompressBudgetScope&) = delete;

 private:
  uint64_t saved_budget_;
};

// Called by a format whose check of its own result failed (the result is then dropped and the input kept). That is
// a bug in the format's writer, never in the input: the fuzz harness treats it as a failure. Counted per thread.
void ReportVerificationFailure();
uint64_t VerificationFailureCount();

// Raw deflate and zlib streams compressed with zopfli, using the configured number of iterations.
MallocBuffer ZopfliDeflateRaw(const uint8_t* data, size_t size);
MallocBuffer ZopfliZlib(const uint8_t* data, size_t size);

#endif  // LEANIFY_H_
