#include "leanify.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string_view>

#include <zopfli/deflate.h>
#include <zopfli/zlib_container.h>
#include <zopflipng/lodepng/lodepng.h>

#include "log.h"
#include "formats/data_uri.h"
#include "formats/dwf.h"
#include "formats/format.h"
#include "formats/gft.h"
#include "formats/gz.h"
#include "formats/icns.h"
#include "formats/ico.h"
#include "formats/jpeg.h"
#include "formats/json.h"
#include "formats/lua.h"
#include "formats/mime.h"
#include "formats/pdf.h"
#include "formats/pe.h"
#include "formats/png.h"
#include "formats/rdb.h"
#include "formats/swf.h"
#include "formats/tar.h"
#include "formats/vcf.h"
#include "formats/webp.h"
#include "formats/woff.h"
#include "formats/xml.h"
#include "formats/zip.h"
#include "utils.h"
#include "options.h"

using std::string;

namespace {

// Decompressed bytes the top-level file currently being processed (on this thread) may still produce.
thread_local uint64_t decompress_budget = 0;
thread_local uint64_t verification_failures = 0;
constexpr uint64_t kMinDecompressBudget = 1ull << 30;  // 1 GiB
constexpr uint64_t kDecompressBudgetFactor = 32;

bool HasMagic(const void* data, size_t size, const uint8_t* magic, size_t magic_size) {
  return size >= magic_size && memcmp(data, magic, magic_size) == 0;
}

}  // namespace

bool ReserveDecompressBudget(uint64_t size) {
  if (size > decompress_budget)
    return false;
  decompress_budget -= size;
  return true;
}

void ReportVerificationFailure() {
  verification_failures++;
}

uint64_t VerificationFailureCount() {
  return verification_failures;
}

DecompressBudgetScope::DecompressBudgetScope(size_t file_size, uint64_t times) : saved_budget_(decompress_budget) {
  decompress_budget = times * std::max(kMinDecompressBudget, kDecompressBudgetFactor * file_size);
}

DecompressBudgetScope::~DecompressBudgetScope() {
  decompress_budget = saved_budget_;
}

bool Inflate(const uint8_t* src, size_t src_len, bool zlib, MallocBuffer* out) {
  *out = MallocBuffer();
  if (decompress_budget == 0)
    return false;
  LodePNGDecompressSettings settings = lodepng_default_decompress_settings;
  settings.max_output_size = static_cast<size_t>(std::min<uint64_t>(decompress_budget, SIZE_MAX));
  uint8_t* data = nullptr;
  size_t size = 0;
  unsigned error = zlib ? lodepng_zlib_decompress(&data, &size, src, src_len, &settings)
                        : lodepng_inflate(&data, &size, src, src_len, &settings);
  MallocBuffer result{ std::unique_ptr<uint8_t[], FreeDeleter>(data), size };
  if (error || !data || !ReserveDecompressBudget(size)) {
    if (error == 109)  // lodepng: max_output_size exceeded
      LogError("Decompressed data exceeds the size limit, skipping.");
    return false;
  }
  *out = std::move(result);
  return true;
}

namespace {

ZopfliOptions MakeZopfliOptions() {
  ZopfliOptions options;
  ZopfliInitOptions(&options);
  options.numiterations = GetOptions().iterations;
  return options;
}

}  // namespace

MallocBuffer ZopfliDeflateRaw(const uint8_t* data, size_t size) {
  ZopfliOptions options = MakeZopfliOptions();
  uint8_t bp = 0;
  uint8_t* out = nullptr;
  size_t out_size = 0;
  ZopfliDeflate(&options, 2, 1, data, size, &bp, &out, &out_size);
  return { std::unique_ptr<uint8_t[], FreeDeleter>(out), out_size };
}

MallocBuffer ZopfliZlib(const uint8_t* data, size_t size) {
  ZopfliOptions options = MakeZopfliOptions();
  uint8_t* out = nullptr;
  size_t out_size = 0;
  ZopfliZlibCompress(&options, data, size, &out, &out_size);
  return { std::unique_ptr<uint8_t[], FreeDeleter>(out), out_size };
}

namespace {

using FormatFactory = std::unique_ptr<Format> (*)(void* data, size_t size, int depth);

template <typename T>
std::unique_ptr<Format> Make(void* data, size_t size, int depth) {
  return std::make_unique<T>(data, size, depth);
}

// Text formats have no magic and are recognised by their file extension (upper case).
struct ExtensionRule {
  std::array<std::string_view, 5> extensions;
  FormatFactory make;
};

const ExtensionRule kExtensionRules[] = {
  { { "HTML", "HTM", "JS", "CSS" }, Make<DataURI> },
  { { "JSON" }, Make<Json> },
  { { "VCF", "VCARD" }, Make<Vcf> },
  { { "MHT", "MHTML", "MIM", "MIME", "EML" }, Make<Mime> },
};

// Binary formats, recognised by the magic bytes they start with. The first match wins.
struct MagicRule {
  const char* name;
  const uint8_t* magic;
  size_t magic_size;
  FormatFactory make;
};

#define MAGIC_RULE(name, magic, type) { name, magic, sizeof(magic), Make<type> }
const MagicRule kMagicRules[] = {
  MAGIC_RULE("PNG", Png::header_magic, Png),
  MAGIC_RULE("JPEG", Jpeg::header_magic, Jpeg),
  MAGIC_RULE("Lua", Lua::header_magic, Lua),
  MAGIC_RULE("ZIP", Zip::header_magic, Zip),
  MAGIC_RULE("PE", Pe::header_magic, Pe),
  MAGIC_RULE("PDF", Pdf::header_magic, Pdf),
  MAGIC_RULE("GZ", Gz::header_magic, Gz),
  MAGIC_RULE("ICO", Ico::header_magic, Ico),
  MAGIC_RULE("ICNS", Icns::header_magic, Icns),
  MAGIC_RULE("WOFF", Woff::header_magic, Woff),
  MAGIC_RULE("DWF", Dwf::header_magic, Dwf),
  MAGIC_RULE("GFT", Gft::header_magic, Gft),
  MAGIC_RULE("RDB", Rdb::header_magic, Rdb),
  MAGIC_RULE("SWF", Swf::header_magic, Swf),
  MAGIC_RULE("SWF", Swf::header_magic_deflate, Swf),
  MAGIC_RULE("SWF", Swf::header_magic_lzma, Swf),
};
#undef MAGIC_RULE

// The upper-case extension of |filename|, or "" if it has none.
string UpperExtension(const string& filename) {
  size_t dot = filename.find_last_of('.');
  if (dot == string::npos)
    return "";
  string ext = filename.substr(dot + 1);
  for (auto& c : ext)
    c &= ~0x20;
  return ext;
}

// A vCard need not start with its magic, so look for it near the beginning.
bool LooksLikeVcard(const void* data, size_t size) {
  const string vcard_magic = "BEGIN:VCARD";
  const char* fp = static_cast<const char*>(data);
  const char* search_end = fp + std::min(static_cast<size_t>(1024), size);
  return std::search(fp, search_end, vcard_magic.begin(), vcard_magic.end()) < search_end;
}

}  // namespace

std::unique_ptr<Format> GetType(void* file_pointer, size_t file_size, const string& filename, int depth) {
  if (depth > GetOptions().max_depth) {
    VerbosePrint("Max depth ", GetOptions().max_depth, " reached, skipping.");
    return std::make_unique<Format>(file_pointer, file_size, depth);
  }

  const string ext = UpperExtension(filename);
  if (!ext.empty()) {
    for (const auto& rule : kExtensionRules) {
      if (std::find(rule.extensions.begin(), rule.extensions.end(), ext) != rule.extensions.end()) {
        VerbosePrint(ext, " detected.");
        return rule.make(file_pointer, file_size, depth);
      }
    }
  }

  for (const auto& rule : kMagicRules) {
    if (HasMagic(file_pointer, file_size, rule.magic, rule.magic_size)) {
      VerbosePrint(rule.name, " detected.");
      return rule.make(file_pointer, file_size, depth);
    }
  }

  if (Webp::IsWebp(file_pointer, file_size)) {
    VerbosePrint("WebP detected.");
    return std::make_unique<Webp>(file_pointer, file_size, depth);
  }

  // Formats without magic are probed last, cheapest first.
  if (LooksLikeVcard(file_pointer, file_size)) {
    VerbosePrint("VCF detected.");
    return std::make_unique<Vcf>(file_pointer, file_size, depth);
  }

  // tar has no magic (ustar is optional): check the first record's checksum.
  if (auto t = std::make_unique<Tar>(file_pointer, file_size, depth); t->IsValid()) {
    VerbosePrint("tar detected.");
    return t;
  }

  // XML has no magic either: it has to parse without errors. Every encoding pugixml reads stores '<' as a 0x3C byte,
  // so a file without one cannot be XML and is not parsed at all.
  if (memchr(file_pointer, '<', file_size) == nullptr) {
    VerbosePrint("Format not supported!");
    return std::make_unique<Format>(file_pointer, file_size, depth);
  }
  if (auto x = std::make_unique<Xml>(file_pointer, file_size, depth); x->IsValid()) {
    VerbosePrint("XML detected.");
    return x;
  }

  VerbosePrint("Format not supported!");
  // for unsupported format, just memmove it.
  return std::make_unique<Format>(file_pointer, file_size, depth);
}

// Leanify the file
// and move the file ahead size_leanified bytes
// the new location of the file will be file_pointer - size_leanified
// it's designed this way to avoid extra memmove or memcpy
// return new size
size_t LeanifyFile(void* file_pointer, size_t file_size, size_t size_leanified /*= 0*/,
                   const string& filename /*= ""*/, int depth /*= 1*/) {
  if (file_pointer == nullptr || file_size == 0) {
    return file_size;
  }
  auto f = GetType(file_pointer, file_size, filename, depth);
  return f->Leanify(size_leanified);
}

size_t ZlibRecompress(uint8_t* src, size_t src_len, size_t size_leanified /*= 0*/) {
  if (!GetOptions().fast) {
    MallocBuffer uncompressed;
    if (!Inflate(src, src_len, /*zlib=*/true, &uncompressed)) {
      LogError("Decompress Zlib data failed.");
    } else {
      MallocBuffer compressed = ZopfliZlib(uncompressed.get(), uncompressed.size);
      if (compressed.size < src_len) {
        memcpy(src - size_leanified, compressed.get(), compressed.size);
        return compressed.size;
      }
    }
  }

  memmove(src - size_leanified, src, src_len);
  return src_len;
}