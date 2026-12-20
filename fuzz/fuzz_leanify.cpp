// libFuzzer target for Leanify (fuzz/README.md). Built once per format: FUZZ_FORMAT names the format the input is
// given to (its magic bytes are put in front of the input when they are missing, or it gets the format's file
// extension), or "leanify" for plain detection, the way the command line sees a file.
//
// Oracles, besides the sanitizers:
//   - the result is never larger than the input;
//   - two runs give the same bytes, one of them written in place to an earlier position (the Format contract);
//   - no format rejects its own result in its verification step (ReportVerificationFailure).
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <streambuf>
#include <string>
#include <vector>

#include "../formats/dwf.h"
#include "../formats/gft.h"
#include "../formats/gz.h"
#include "../formats/icns.h"
#include "../formats/ico.h"
#include "../formats/jpeg.h"
#include "../formats/lua.h"
#include "../formats/pdf.h"
#include "../formats/pe.h"
#include "../formats/png.h"
#include "../formats/rdb.h"
#include "../formats/swf.h"
#include "../formats/woff.h"
#include "../formats/zip.h"
#include "../bytes.h"
#include "../leanify.h"
#include "../options.h"

#ifndef FUZZ_FORMAT
#define FUZZ_FORMAT leanify
#endif
#define FUZZ_STRINGIFY2(x) #x
#define FUZZ_STRINGIFY(x) FUZZ_STRINGIFY2(x)

namespace {

struct Target {
  const char* name;
  const uint8_t* magic;  // put in front of inputs that lack it
  size_t magic_size;
  const char* filename;  // for formats chosen by extension
};

const uint8_t kWebpHeader[] = { 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P' };

#define MAGIC_TARGET(name, magic) { name, magic, sizeof(magic), "" }
#define EXTENSION_TARGET(name, filename) { name, nullptr, 0, filename }
const Target kTargets[] = {
  EXTENSION_TARGET("leanify", ""),
  MAGIC_TARGET("png", Png::header_magic),
  MAGIC_TARGET("jpeg", Jpeg::header_magic),
  MAGIC_TARGET("lua", Lua::header_magic),
  MAGIC_TARGET("zip", Zip::header_magic),
  MAGIC_TARGET("pe", Pe::header_magic),
  MAGIC_TARGET("pdf", Pdf::header_magic),
  MAGIC_TARGET("gz", Gz::header_magic),
  MAGIC_TARGET("ico", Ico::header_magic),
  MAGIC_TARGET("icns", Icns::header_magic),
  MAGIC_TARGET("woff", Woff::header_magic),
  MAGIC_TARGET("dwf", Dwf::header_magic),
  MAGIC_TARGET("gft", Gft::header_magic),
  MAGIC_TARGET("rdb", Rdb::header_magic),
  MAGIC_TARGET("swf", Swf::header_magic_deflate),
  // "RIFF" <size> "WEBP": the size is filled in when the header is put in front (see LLVMFuzzerTestOneInput).
  MAGIC_TARGET("webp", kWebpHeader),
  EXTENSION_TARGET("json", "fuzz.json"),
  EXTENSION_TARGET("html", "fuzz.html"),
  EXTENSION_TARGET("vcf", "fuzz.vcf"),
  EXTENSION_TARGET("mime", "fuzz.eml"),
};
#undef MAGIC_TARGET
#undef EXTENSION_TARGET

// Larger inputs only slow the fuzzer down (zopfli), they don't reach new code.
constexpr size_t kMaxInputSize = 256 << 10;
// Position of the second run's result: the input is placed this far behind it, as for a file inside a container.
constexpr size_t kShift = 13;

const Target* target = nullptr;

// Swallows Leanify's messages, which would otherwise flood the fuzzer's output.
class NullBuffer : public std::streambuf {
 protected:
  int overflow(int c) override { return c; }
};
NullBuffer null_buffer;

[[noreturn]] void Fail(const char* what, size_t input_size, size_t result_size) {
  fprintf(stderr, "fuzz_%s: %s (input %zu bytes, result %zu bytes)\n", target->name, what, input_size, result_size);
  abort();
}

// The options for one input are taken from a hash of it, so that a crash reproduces from the input alone.
Options OptionsFor(const std::vector<uint8_t>& input) {
  uint32_t hash = 2166136261u;  // FNV-1a
  for (uint8_t c : input)
    hash = (hash ^ c) * 16777619u;
  Options options;
  options.iterations = 1;
  options.fast = hash % 4 != 0;  // recompression is slow, so most inputs skip it
  options.keep_icc_profile = hash & 0x10;
  options.jpeg.keep_exif = hash & 0x20;
  options.pdf.linearize = static_cast<Options::Pdf::Linearize>((hash >> 8) % 3);
  options.pdf.process_embedded_files = hash & 0x40;
  options.lossy_transparent = hash & 0x80;
  // Lossy WebP searches the quality with a metric at each step, so it is the slowest path: one input in four of
  // those that are not in fast mode.
  constexpr double kWebpLossyTargets[] = { 0, 0, 0, 0, 0, 50, 70, 90 };
  options.webp.lossy_target = kWebpLossyTargets[(hash >> 12) % 8];
  // Lossy JPEG likewise (jpegli encodes and a metric at each step of the search).
  options.jpeg.lossy_target = kWebpLossyTargets[(hash >> 15) % 8];
  // The SVG encoding options exclude each other.
  options.svg.force_utf8 = (hash >> 18) % 3 == 1;
  options.svg.skip_non_utf8 = (hash >> 18) % 3 == 2;
  return options;
}

// Leanifies |input| with its first byte placed |shift| bytes into a buffer, and returns the result.
std::vector<uint8_t> Run(const std::vector<uint8_t>& input, size_t shift) {
  std::vector<uint8_t> buffer(shift + input.size());
  memcpy(buffer.data() + shift, input.data(), input.size());
  DecompressBudgetScope budget(input.size());
  const size_t size = LeanifyFile(buffer.data() + shift, input.size(), shift, target->filename);
  if (size > input.size())
    Fail("result larger than the input", input.size(), size);
  buffer.resize(size);
  return buffer;
}

}  // namespace

extern "C" int LLVMFuzzerInitialize(int*, char***) {
  for (const Target& t : kTargets) {
    if (strcmp(t.name, FUZZ_STRINGIFY(FUZZ_FORMAT)) == 0)
      target = &t;
  }
  if (target == nullptr) {
    fprintf(stderr, "unknown FUZZ_FORMAT %s\n", FUZZ_STRINGIFY(FUZZ_FORMAT));
    abort();
  }
  std::cout.rdbuf(&null_buffer);
  std::cerr.rdbuf(&null_buffer);
  return 0;
}

extern "C" int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size) {
  if (size > kMaxInputSize)
    return 0;
  std::vector<uint8_t> input;
  const bool webp = target->magic == kWebpHeader;
  // WebP: "RIFF" and "WEBP" are checked, the size between them is left to the fuzzer.
  const bool has_magic =
      webp ? size >= 12 && memcmp(data, "RIFF", 4) == 0 && memcmp(data + 8, "WEBP", 4) == 0
           : target->magic_size == 0 ||  // no magic: the empty input has a null |data|, which memcmp must not get
                 (size >= target->magic_size && memcmp(data, target->magic, target->magic_size) == 0);
  if (target->magic_size && !has_magic)
    input.assign(target->magic, target->magic + target->magic_size);
  input.insert(input.end(), data, data + size);
  if (webp && !has_magic)
    WriteLE32(&input[4], static_cast<uint32_t>(input.size() - 8));
  if (input.empty())
    return 0;  // buffer.data() would be null, and glibc declares memcpy's arguments nonnull
  SetOptions(OptionsFor(input));

  const uint64_t failures = VerificationFailureCount();
  const std::vector<uint8_t> first = Run(input, 0);
  if (VerificationFailureCount() != failures)
    Fail("a format rejected its own result in verification", input.size(), first.size());
  if (Run(input, kShift) != first)
    Fail("two runs differ (nondeterminism, or the in-place write at an offset is wrong)", input.size(), first.size());
  return 0;
}
