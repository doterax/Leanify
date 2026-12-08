#include "leanify.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <memory>

#include <zopfli/deflate.h>
#include <zopfli/zlib_container.h>
#include <zopflipng/lodepng/lodepng.h>

#include "formats/data_uri.h"
#include "formats/dwf.h"
#include "formats/format.h"
#include "formats/gft.h"
#include "formats/gz.h"
#include "formats/ico.h"
#include "formats/jpeg.h"
#include "formats/json.h"
#include "formats/lua.h"
#include "formats/mime.h"
#include "formats/pe.h"
#include "formats/png.h"
#include "formats/rdb.h"
#include "formats/swf.h"
#include "formats/tar.h"
#include "formats/vcf.h"
#include "formats/xml.h"
#include "formats/zip.h"
#include "utils.h"
#include "options.h"

using std::cerr;
using std::endl;
using std::string;

namespace {

// Decompressed bytes the top-level file currently being processed (on this thread) may still produce.
thread_local uint64_t decompress_budget = 0;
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

DecompressBudgetScope::DecompressBudgetScope(size_t file_size) : saved_budget_(decompress_budget) {
  decompress_budget = std::max(kMinDecompressBudget, kDecompressBudgetFactor * file_size);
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
      cerr << "Decompressed data exceeds the size limit, skipping." << endl;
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

std::unique_ptr<Format> GetType(void* file_pointer, size_t file_size, const string& filename, int depth) {
  if (depth > GetOptions().max_depth) {
    VerbosePrint("Max depth ", GetOptions().max_depth, " reached, skipping.");
    return std::make_unique<Format>(file_pointer, file_size, depth);
  }

  if (!filename.empty()) {
    size_t dot = filename.find_last_of('.');
    if (dot != string::npos) {
      string ext = filename.substr(dot + 1);
      // toupper
      for (auto& c : ext)
        c &= ~0x20;

      if (ext == "HTML" || ext == "HTM" || ext == "JS" || ext == "CSS") {
        VerbosePrint(ext, " detected.");
        return std::make_unique<DataURI>(file_pointer, file_size, depth);
      }
      if (ext == "JSON") {
        VerbosePrint("JSON detected.");
        return std::make_unique<Json>(file_pointer, file_size, depth);
      }
      if (ext == "VCF" || ext == "VCARD") {
        VerbosePrint(ext, " detected.");
        return std::make_unique<Vcf>(file_pointer, file_size, depth);
      }
      if (ext == "MHT" || ext == "MHTML" || ext == "MIM" || ext == "MIME" || ext == "EML") {
        VerbosePrint(ext, " detected.");
        return std::make_unique<Mime>(file_pointer, file_size, depth);
      }
    }
  }
  if (HasMagic(file_pointer, file_size, Png::header_magic, sizeof(Png::header_magic))) {
    VerbosePrint("PNG detected.");
    return std::make_unique<Png>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Jpeg::header_magic, sizeof(Jpeg::header_magic))) {
    VerbosePrint("JPEG detected.");
    return std::make_unique<Jpeg>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Lua::header_magic, sizeof(Lua::header_magic))) {
    VerbosePrint("Lua detected.");
    return std::make_unique<Lua>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Zip::header_magic, sizeof(Zip::header_magic))) {
    VerbosePrint("ZIP detected.");
    return std::make_unique<Zip>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Pe::header_magic, sizeof(Pe::header_magic))) {
    VerbosePrint("PE detected.");
    return std::make_unique<Pe>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Gz::header_magic, sizeof(Gz::header_magic))) {
    VerbosePrint("GZ detected.");
    return std::make_unique<Gz>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Ico::header_magic, sizeof(Ico::header_magic))) {
    VerbosePrint("ICO detected.");
    return std::make_unique<Ico>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Dwf::header_magic, sizeof(Dwf::header_magic))) {
    VerbosePrint("DWF detected.");
    return std::make_unique<Dwf>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Gft::header_magic, sizeof(Gft::header_magic))) {
    VerbosePrint("GFT detected.");
    return std::make_unique<Gft>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Rdb::header_magic, sizeof(Rdb::header_magic))) {
    VerbosePrint("RDB detected.");
    return std::make_unique<Rdb>(file_pointer, file_size, depth);
  } else if (HasMagic(file_pointer, file_size, Swf::header_magic, sizeof(Swf::header_magic)) ||
             HasMagic(file_pointer, file_size, Swf::header_magic_deflate, sizeof(Swf::header_magic_deflate)) ||
             HasMagic(file_pointer, file_size, Swf::header_magic_lzma, sizeof(Swf::header_magic_lzma))) {
    VerbosePrint("SWF detected.");
    return std::make_unique<Swf>(file_pointer, file_size, depth);
  } else {
    // Search for vcard magic which might not be at the very beginning.
    const string vcard_magic = "BEGIN:VCARD";
    const char* fp = static_cast<char*>(file_pointer);
    const char* search_end = fp + std::min(static_cast<size_t>(1024), file_size);
    if (std::search(fp, search_end, vcard_magic.begin(), vcard_magic.end()) < search_end) {
      VerbosePrint("VCF detected.");
      return std::make_unique<Vcf>(file_pointer, file_size, depth);
    }

    // tar file does not have header magic
    // ustar is optional
    {
      auto t = std::make_unique<Tar>(file_pointer, file_size, depth);
      // checking first record checksum
      if (t->IsValid()) {
        VerbosePrint("tar detected.");
        return t;
      }
    }

    // XML file does not have header magic
    // have to parse and see if there are any errors.
    {
      auto x = std::make_unique<Xml>(file_pointer, file_size, depth);
      if (x->IsValid()) {
        VerbosePrint("XML detected.");
        return x;
      }
    }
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
      cerr << "Decompress Zlib data failed." << endl;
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