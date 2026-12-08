#include "swf.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include <LZMA/Alloc.h>
#include <LZMA/LzmaDec.h>
#include <LZMA/LzmaEnc.h>
#include <zopflipng/lodepng/lodepng.h>

#include "../log.h"
#include "../bytes.h"
#include "../leanify.h"
#include "../utils.h"
#include "../options.h"

using std::vector;

const uint8_t Swf::header_magic[] = { 'F', 'W', 'S' };
const uint8_t Swf::header_magic_deflate[] = { 'C', 'W', 'S' };
const uint8_t Swf::header_magic_lzma[] = { 'Z', 'W', 'S' };

namespace {

void UpdateTagLength(uint8_t* tag_content, size_t header_length, size_t new_length) {
  if (header_length == 6)
    WriteLE32(tag_content - 4, static_cast<uint32_t>(new_length));
  else
    *(tag_content - 2) += (new_length & 0x3F) - (*(tag_content - 2) & 0x3F);
}

size_t GetRECTSize(uint8_t* rect) {
  // The first 5 bits.
  uint8_t nbits = *rect >> 3;
  // Xmin, Xmax, Ymin, Ymax takes nbits each, round the sum to bytes.
  return (5 + nbits * 4 + 7) / 8;
}

bool LZMACompress(const uint8_t* src, size_t src_len, vector<uint8_t>* out) {
  // Reserve enough space.
  out->resize(src_len + src_len / 8 + LZMA_PROPS_SIZE);

  CLzmaEncProps props;
  LzmaEncProps_Init(&props);
  props.level = 9;
  // Word size (the number of fast bytes)
  props.fb = 256;
  // MatchFinderCycles
  props.mc = 1 << 30;
  // We already know uncompressed data size, use it to reduce dictionary size.
  props.reduceSize = src_len;
  // SWF need end mark
  props.writeEndMark = 1;

  size_t out_size = out->size() - LZMA_PROPS_SIZE, props_size = LZMA_PROPS_SIZE;
  if (LzmaEncode(out->data() + LZMA_PROPS_SIZE, &out_size, src, src_len, &props, out->data(), &props_size,
                 props.writeEndMark, nullptr, &g_Alloc, &g_Alloc))
    return false;

  out->resize(props_size + out_size);
  return true;
}

bool LZMADecompress(const uint8_t* src, size_t src_len, uint8_t* dst, size_t dst_len) {
  size_t decompressed_size = dst_len, lzma_size = src_len - LZMA_PROPS_SIZE;
  ELzmaStatus status;
  if (LzmaDecode(dst, &decompressed_size, src + LZMA_PROPS_SIZE, &lzma_size, src, LZMA_PROPS_SIZE, LZMA_FINISH_END,
                 &status, &g_Alloc))
    return false;

  return decompressed_size == dst_len;
}

// Leanifies the tags of an uncompressed SWF body (|in_len| bytes after the 8-byte file header) in place: embedded
// images and zlib streams are recompressed, metadata is removed, and every tag is moved down over the bytes saved so
// far. Returns the number of bytes saved; the body then ends at in_buffer + in_len - result.
size_t LeanifyTags(uint8_t* in_buffer, uint32_t in_len, int depth) {
  size_t tag_size_leanified = 0;
  // parsing SWF tags
  uint8_t* p = in_buffer + GetRECTSize(in_buffer);  // skip FrameSize which is a RECT
  p += 4;                                           // skip FrameRate(2 Byte) + FrameCount(2 Byte) = 4 Byte
  while (p + 2 <= in_buffer + in_len) {
    uint16_t tag_type = ReadLE16(p) >> 6;
    uint32_t tag_length = *p & 0x3F;
    size_t tag_header_length = 2;
    if (tag_length == 0x3F) {
      if (p + 6 > in_buffer + in_len)
        break;
      tag_length = ReadLE32(p + 2);
      tag_header_length += 4;
    }

    memmove(p - tag_size_leanified, p, tag_header_length);
    p += tag_header_length;

    if (tag_length > in_len || p - in_buffer + tag_length > in_len) {
      VerbosePrint("SWF tag too long: ", tag_length);
      break;
    }

    // Moves the tag's content down unchanged (also for tags too short to be what their type says).
    auto copy_tag = [&]() { memmove(p - tag_size_leanified, p, tag_length); };

    switch (tag_type) {
      // DefineBitsLossless
      case 20:
      // DefineBitsLossless2
      case 36: {
        VerbosePrint("DefineBitsLossless tag found.");
        // CharacterId (2), BitmapFormat (1), BitmapWidth (2), BitmapHeight (2), and for colour-mapped images
        // (BitmapFormat 3) BitmapColorTableSize (1); the zlib stream follows.
        if (tag_length < 3) {
          VerbosePrint("SWF tag too short: ", tag_length);
          copy_tag();
          break;
        }
        size_t header_size = 7 + (p[2] == 3);
        if (header_size > tag_length) {
          VerbosePrint("SWF tag too short: ", tag_length);
          copy_tag();
          break;
        }
        memmove(p - tag_size_leanified, p, header_size);

        // recompress Zlib bitmap data
        size_t new_data_size = ZlibRecompress(p + header_size, tag_length - header_size, tag_size_leanified);

        UpdateTagLength(p - tag_size_leanified, tag_header_length, header_size + new_data_size);
        tag_size_leanified += tag_length - header_size - new_data_size;
        break;
      }
      // DefineBitsJPEG2
      case 21: {
        VerbosePrint("DefineBitsJPEG2 tag found.");
        if (tag_length < 2) {
          VerbosePrint("SWF tag too short: ", tag_length);
          copy_tag();
          break;
        }
        // copy id
        WriteLE16(p - tag_size_leanified, ReadLE16(p));

        // Leanify embedded image
        size_t new_size = LeanifyFile(p + 2, tag_length - 2, tag_size_leanified, "", depth + 1);

        UpdateTagLength(p - tag_size_leanified, tag_header_length, 2 + new_size);
        tag_size_leanified += tag_length - 2 - new_size;
        break;
      }
      // DefineBitsJPEG3: CharacterId (2), AlphaDataOffset (4)
      case 35:
      // DefineBitsJPEG4: CharacterId (2), AlphaDataOffset (4), DeblockParam (2)
      case 90: {
        size_t header_size = tag_type == 90 ? 8 : 6;
        VerbosePrint("DefineBitsJPEG", header_size / 2, " tag found.");
        if (header_size > tag_length) {
          VerbosePrint("SWF tag too short: ", tag_length);
          copy_tag();
          break;
        }
        uint32_t img_size = ReadLE32(p + 2);
        if (img_size > tag_length || header_size + img_size > tag_length) {
          VerbosePrint("SWF tag too short: ", tag_length);
          copy_tag();
          break;
        }
        // Move the whole header (read img_size first: the move may overwrite it), then fix AlphaDataOffset.
        memmove(p - tag_size_leanified, p, header_size);

        // Leanify embedded image
        size_t new_img_size = LeanifyFile(p + header_size, img_size, tag_size_leanified, "", depth + 1);
        WriteLE32(p + 2 - tag_size_leanified, static_cast<uint32_t>(new_img_size));

        // recompress alpha data
        size_t new_alpha_data_size = ZlibRecompress(p + header_size + img_size, tag_length - img_size - header_size,
                                                    tag_size_leanified + img_size - new_img_size);

        size_t new_tag_size = new_img_size + new_alpha_data_size + header_size;
        UpdateTagLength(p - tag_size_leanified, tag_header_length, new_tag_size);
        tag_size_leanified += tag_length - new_tag_size;
        break;
      }
      // Metadata
      case 77:
        VerbosePrint("Metadata removed.");
        tag_size_leanified += tag_length + tag_header_length;
        break;
      // FileAttributes
      case 69:
        if (tag_length >= 1)
          *p &= ~(1 << 4);  // set HasMetadata bit to 0
        copy_tag();
        break;
      default:
        copy_tag();
    }
    p += tag_length;
  }

  // If parsing stopped early (malformed tag, trailing bytes), the rest still has to move down with everything else.
  uint8_t* const in_end = in_buffer + in_len;
  if (p < in_end && tag_size_leanified)
    memmove(p - tag_size_leanified, p, in_end - p);

  return tag_size_leanified;
}

}  // namespace

size_t Swf::Leanify(size_t size_leanified /*= 0*/) {
  char compression = *fp_;
  if (GetOptions().fast && compression != 'F')
    return Format::Leanify(size_leanified);

  if (size_ < 8) {
    LogError("SWF file too small!");
    return Format::Leanify(size_leanified);
  }

  uint8_t* in_buffer = fp_ + 8;
  uint32_t in_len = ReadLE32(fp_ + 4);
  if (in_len < 9) {
    LogError("invalid file size in header: ", in_len);
    return Format::Leanify(size_leanified);
  }
  in_len -= 8;

  // If SWF is compressed, decompress it first. in_buffer then points into one of these, which own the data.
  MallocBuffer inflated;
  vector<uint8_t> lzma_decoded;
  if (compression == 'C') {
    // deflate
    VerbosePrint("SWF is compressed with deflate.");
    if (!Inflate(in_buffer, size_ - 8, /*zlib=*/true, &inflated) || inflated.size != in_len) {
      LogError("SWF file corrupted!");
      return Format::Leanify(size_leanified);
    }
    in_buffer = inflated.get();
  } else if (compression == 'Z') {
    // LZMA
    VerbosePrint("SWF is compressed with LZMA.");
    if (size_ < 4 + 12 + LZMA_PROPS_SIZE) {
      LogError("SWF file too small!");
      return Format::Leanify(size_leanified);
    }
    // | 4 bytes         | 4 bytes   | 4 bytes       | 5 bytes    | n bytes   | 6 bytes         |
    // | 'ZWS' + version | scriptLen | compressedLen | LZMA props | LZMA data | LZMA end marker |
    // check compressed length
    const size_t lzma_data_size = size_ - 12 - LZMA_PROPS_SIZE;
    if (ReadLE32(in_buffer) != lzma_data_size) {
      LogError("SWF file corrupted!");
      return Format::Leanify(size_leanified);
    }
    // The decompressed size comes from the header and is allocated before decoding, so a tiny file could ask for
    // gigabytes. LZMA cannot compress much better than about 7,300:1 (a 273-byte repeat costs at least ~0.3 bits in
    // its range coder; xz reaches about 7,000:1 on zeros), so a larger claim is not genuine.
    constexpr uint64_t kMaxLzmaRatio = 16384;
    if (in_len > static_cast<uint64_t>(lzma_data_size) * kMaxLzmaRatio + 65536) {
      LogError("SWF file corrupted!");
      return Format::Leanify(size_leanified);
    }
    // Charge the decompressed size before allocating.
    if (!ReserveDecompressBudget(in_len)) {
      LogError("Decompressed data exceeds the size limit, skipping.");
      return Format::Leanify(size_leanified);
    }
    lzma_decoded.resize(in_len);
    if (!LZMADecompress(in_buffer + 4, size_ - 12, lzma_decoded.data(), in_len)) {
      LogError("SWF file corrupted!");
      return Format::Leanify(size_leanified);
    }
    in_buffer = lzma_decoded.data();
  } else {
    VerbosePrint("SWF is not compressed.");
    if (in_len + 8 > size_) {
      LogError("SWF file too small!");
      return Format::Leanify(size_leanified);
    }
  }

  size_t tag_size_leanified = LeanifyTags(in_buffer, in_len, depth_);
  VerbosePrint("Uncompressed SWF tags leanified: ", tag_size_leanified);
  in_len -= tag_size_leanified;

  if (GetOptions().fast) {
    // write header
    fp_ -= size_leanified;
    memmove(fp_, fp_ + size_leanified, 4);

    // decompressed size (including header)
    size_ = in_len + 8;
    WriteLE32(fp_ + 4, static_cast<uint32_t>(size_));

    memmove(fp_ + 8, fp_ + 8 + size_leanified, in_len);
    return size_;
  }

  uint8_t version = fp_[3];

  fp_ -= size_leanified;

  // Used when recompression does not pay off. Compressed input is still intact in fp_, but uncompressed input has
  // already been rewritten in place (tags compacted), so it must be written out as such, with its new length.
  auto keep_uncompressed_or_original = [&]() {
    if (compression == 'F') {
      memmove(fp_, fp_ + size_leanified, 4);
      size_ = in_len + 8;
      WriteLE32(fp_ + 4, static_cast<uint32_t>(size_));
      memmove(fp_ + 8, in_buffer, in_len);
    } else {
      memmove(fp_, fp_ + size_leanified, size_);
    }
  };

  if (version >= 13) {
    // compress with LZMA
    vector<uint8_t> lzma_data;
    if (!LZMACompress(in_buffer, in_len, &lzma_data)) {
      LogError("LZMA compression failed.");
      lzma_data.clear();
    }
    if (!lzma_data.empty() && lzma_data.size() + 12 < size_) {
      size_ = lzma_data.size() + 12;

      // write header
      memcpy(fp_, header_magic_lzma, sizeof(header_magic_lzma));

      // write SWF version
      fp_[3] = version;

      // decompressed size (including header)
      WriteLE32(fp_ + 4, in_len + 8);

      // compressed size: LZMA data + end mark
      WriteLE32(fp_ + 8, static_cast<uint32_t>(lzma_data.size() - LZMA_PROPS_SIZE));

      memcpy(fp_ + 12, lzma_data.data(), lzma_data.size());
    } else {
      keep_uncompressed_or_original();
    }
  } else {
    // compress with deflate
    MallocBuffer compressed = ZopfliZlib(in_buffer, in_len);
    const size_t new_size = compressed.size;
    if (new_size + 8 < size_) {
      size_ = new_size + 8;

      // write header
      memcpy(fp_, header_magic_deflate, sizeof(header_magic_deflate));

      // write SWF version
      fp_[3] = version;

      // decompressed size (including header)
      WriteLE32(fp_ + 4, in_len + 8);

      memcpy(fp_ + 8, compressed.get(), new_size);
    } else {
      keep_uncompressed_or_original();
    }
  }

  return size_;
}
