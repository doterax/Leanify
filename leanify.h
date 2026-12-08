#ifndef LEANIFY_H_
#define LEANIFY_H_

#include <cstddef>
#include <cstdint>
#include <string>

extern int max_depth;

size_t LeanifyFile(void* file_pointer, size_t file_size, size_t size_leanified = 0,
                   const std::string& filename = "", int depth = 1);

size_t ZlibRecompress(uint8_t* src, size_t src_len, size_t size_leanified = 0);

// Decompress a raw deflate stream (zlib == false) or a zlib stream (zlib == true) into a malloc'ed buffer, charged
// against the decompression budget of the top-level file being processed. Returns false (and leaves *out null) on
// corrupt data or when the budget is exhausted, which protects against zip bombs and self-containing archives.
bool Inflate(const uint8_t* src, size_t src_len, bool zlib, uint8_t** out, size_t* out_len);

// Charge |size| decompressed bytes to the budget (for decoders other than Inflate). Returns false if it is exhausted.
bool ReserveDecompressBudget(uint64_t size);

#endif  // LEANIFY_H_
