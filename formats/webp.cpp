#include "webp.h"

#include <algorithm>
#include <cstring>
#include <mutex>
#include <vector>

#include "../bytes.h"
#include "../leanify.h"
#include "../log.h"

#include "src/dsp/dsp.h"
#include "src/dsp/lossless.h"
#include "src/enc/vp8li_enc.h"
#include "src/utils/bit_writer_utils.h"
#include "src/webp/decode.h"
#include "src/webp/encode.h"

using std::vector;

namespace {

constexpr size_t kRiffHeaderSize = 12;
constexpr size_t kChunkHeaderSize = 8;
constexpr size_t kVp8xSize = 10;
constexpr size_t kAnmfHeaderSize = 16;

constexpr uint8_t kFlagIcc = 0x20;
constexpr uint8_t kFlagAlpha = 0x10;
constexpr uint8_t kFlagExif = 0x08;
constexpr uint8_t kFlagXmp = 0x04;
constexpr uint8_t kFlagAnimation = 0x02;

// ALPH header byte: compression in bits 0-1 (0 raw, 1 lossless), prediction filter in bits 2-3.
constexpr uint8_t kAlphaRaw = 0;
constexpr uint8_t kAlphaLossless = 1;

constexpr uint32_t Tag(const char (&s)[5]) {
  return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) | static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 8 |
         static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 16 |
         static_cast<uint32_t>(static_cast<uint8_t>(s[3])) << 24;
}

constexpr uint32_t kTagVp8x = Tag("VP8X");
constexpr uint32_t kTagVp8 = Tag("VP8 ");
constexpr uint32_t kTagVp8l = Tag("VP8L");
constexpr uint32_t kTagAlph = Tag("ALPH");
constexpr uint32_t kTagAnim = Tag("ANIM");
constexpr uint32_t kTagAnmf = Tag("ANMF");
constexpr uint32_t kTagIccp = Tag("ICCP");
constexpr uint32_t kTagExif = Tag("EXIF");
constexpr uint32_t kTagXmp = Tag("XMP ");

// A chunk of the input: |data| points into the file.
struct Chunk {
  uint32_t tag;
  const uint8_t* data;
  size_t size;
};

// A chunk of the output.
struct OutChunk {
  uint32_t tag;
  vector<uint8_t> data;
};

OutChunk Copy(const Chunk& c) {
  return { c.tag, vector<uint8_t>(c.data, c.data + c.size) };
}

// Splits |len| bytes into chunks. Every chunk, and the pad byte after an odd-sized one, must fit exactly.
bool ParseChunks(const uint8_t* p, size_t len, vector<Chunk>* out) {
  size_t pos = 0;
  while (pos < len) {
    if (len - pos < kChunkHeaderSize)
      return false;
    const uint32_t tag = ReadLE32(p + pos);
    const size_t size = ReadLE32(p + pos + 4);
    pos += kChunkHeaderSize;
    if (size > len - pos)
      return false;
    out->push_back({ tag, p + pos, size });
    pos += size;
    if (size & 1) {
      if (pos == len)
        return false;
      pos++;
    }
  }
  return true;
}

void AppendChunk(uint32_t tag, const uint8_t* data, size_t size, vector<uint8_t>* out) {
  uint8_t header[kChunkHeaderSize];
  WriteLE32(header, tag);
  WriteLE32(header + 4, static_cast<uint32_t>(size));
  out->insert(out->end(), header, header + kChunkHeaderSize);
  out->insert(out->end(), data, data + size);
  if (size & 1)
    out->push_back(0);
}

// A complete file: RIFF header, then |chunks|. Fails if it would exceed the RIFF size limit.
bool BuildFile(const vector<OutChunk>& chunks, vector<uint8_t>* out) {
  out->assign({ 'R', 'I', 'F', 'F', 0, 0, 0, 0, 'W', 'E', 'B', 'P' });
  for (const auto& c : chunks)
    AppendChunk(c.tag, c.data.data(), c.data.size(), out);
  if (out->size() - 8 > UINT32_MAX)
    return false;
  WriteLE32(out->data() + 4, static_cast<uint32_t>(out->size() - 8));
  return true;
}

OutChunk MakeVp8x(uint8_t flags, int width, int height) {
  OutChunk c{ kTagVp8x, vector<uint8_t>(kVp8xSize, 0) };
  c.data[0] = flags;
  const uint32_t w = static_cast<uint32_t>(width - 1), h = static_cast<uint32_t>(height - 1);
  c.data[4] = w & 0xFF;
  c.data[5] = (w >> 8) & 0xFF;
  c.data[6] = (w >> 16) & 0xFF;
  c.data[7] = h & 0xFF;
  c.data[8] = (h >> 8) & 0xFF;
  c.data[9] = (h >> 16) & 0xFF;
  return c;
}

uint32_t ReadLE24(const uint8_t* p) {
  return p[0] | p[1] << 8 | static_cast<uint32_t>(p[2]) << 16;
}

// libwebp fills its function tables on first use, without a lock on Windows. Fill them all once, before any thread
// uses the library; the two static tables (VP8 decoder coefficients, RGB to YUV gamma) are filled by a tiny lossy
// encode and decode.
void InitLibwebp() {
  static std::once_flag once;
  std::call_once(once, [] {
    VP8DspInit();
    VP8LDspInit();
    VP8EncDspInit();
    VP8EncDspCostInit();
    VP8LEncDspInit();
    VP8FiltersInit();
    VP8SSIMDspInit();
    WebPInitAlphaProcessing();
    WebPInitConvertARGBToYUV();
    WebPInitSamplers();
    WebPInitUpsamplers();
    WebPInitYUV444Converters();
    WebPRescalerDspInit();
    uint8_t pixels[4 * 4 * 4];
    for (size_t i = 0; i < sizeof(pixels); i++)
      pixels[i] = static_cast<uint8_t>(i * 37);
    uint8_t* encoded = nullptr;
    const size_t size = WebPEncodeRGBA(pixels, 4, 4, 4 * 4, 75, &encoded);
    if (size) {
      int w, h;
      WebPFree(WebPDecodeRGBA(encoded, size, &w, &h));
    }
    WebPFree(encoded);
  });
}

struct Rgba {
  int width = 0;
  int height = 0;
  vector<uint8_t> pixels;

  bool operator==(const Rgba& o) const { return width == o.width && height == o.height && pixels == o.pixels; }
};

// Whether |result| shows the same image as |original|: every pixel equal, or with --lossy-transparent the same alpha
// everywhere and the same RGB wherever alpha is not 0.
bool SameImage(const Rgba& original, const Rgba& result) {
  if (!GetOptions().lossy_transparent)
    return original == result;
  if (original.width != result.width || original.height != result.height ||
      original.pixels.size() != result.pixels.size())
    return false;
  for (size_t i = 0; i < original.pixels.size(); i += 4) {
    const uint8_t* a = &original.pixels[i];
    const uint8_t* b = &result.pixels[i];
    if (a[3] != b[3] || (a[3] != 0 && memcmp(a, b, 3) != 0))
      return false;
  }
  return true;
}

// Decodes a whole still WebP file, charging the decoded size to the budget.
bool Decode(const uint8_t* data, size_t size, Rgba* out) {
  int w, h;
  if (!WebPGetInfo(data, size, &w, &h) || w <= 0 || h <= 0)
    return false;
  const uint64_t bytes = static_cast<uint64_t>(w) * static_cast<uint64_t>(h) * 4;
  if (!ReserveDecompressBudget(bytes))
    return false;
  out->width = w;
  out->height = h;
  out->pixels.resize(bytes);
  return WebPDecodeRGBAInto(data, size, out->pixels.data(), out->pixels.size(), w * 4) != nullptr;
}

// Lossless encoding needs several copies of the image (transforms, hash chains, backward references): charge them.
bool ReserveEncodeBudget(int width, int height) {
  return ReserveDecompressBudget(static_cast<uint64_t>(width) * static_cast<uint64_t>(height) * 4 * 8);
}

// The VP8L bitstream of |image| encoded losslessly at maximum effort. |exact| keeps every pixel including the colors of
// fully transparent ones; otherwise the encoder chooses those.
bool EncodeVp8lWith(const Rgba& image, bool exact, vector<uint8_t>* out) {
  if (!ReserveEncodeBudget(image.width, image.height))
    return false;
  WebPConfig config;
  WebPPicture picture;
  if (!WebPConfigInit(&config) || !WebPPictureInit(&picture))
    return false;
  config.lossless = 1;
  config.method = 6;
  config.quality = 100;
  config.exact = exact;
  config.thread_level = 0;
  picture.use_argb = 1;
  picture.width = image.width;
  picture.height = image.height;
  WebPMemoryWriter writer;
  WebPMemoryWriterInit(&writer);
  picture.writer = WebPMemoryWrite;
  picture.custom_ptr = &writer;
  bool ok = WebPPictureImportRGBA(&picture, image.pixels.data(), image.width * 4) && WebPEncode(&config, &picture);
  WebPPictureFree(&picture);
  vector<Chunk> chunks;
  ok = ok && writer.size > kRiffHeaderSize &&
       ParseChunks(writer.mem + kRiffHeaderSize, writer.size - kRiffHeaderSize, &chunks) && chunks.size() == 1 &&
       chunks[0].tag == kTagVp8l;
  if (ok)
    out->assign(chunks[0].data, chunks[0].data + chunks[0].size);
  WebPMemoryWriterClear(&writer);
  return ok;
}

// The smallest VP8L bitstream of |image| allowed by the options. With --lossy-transparent and fully transparent pixels,
// both ways are tried: libwebp's choice of hidden colors is a heuristic that sometimes compresses worse than keeping
// them.
bool EncodeVp8l(const Rgba& image, vector<uint8_t>* out) {
  bool transparent = false;
  for (size_t i = 3; i < image.pixels.size() && !transparent; i += 4)
    transparent = image.pixels[i] == 0;
  if (!GetOptions().lossy_transparent || !transparent)
    return EncodeVp8lWith(image, true, out);
  vector<uint8_t> exact;
  const bool have_exact = EncodeVp8lWith(image, true, &exact);
  if (!EncodeVp8lWith(image, false, out) || (have_exact && exact.size() <= out->size())) {
    if (!have_exact)
      return false;
    out->swap(exact);
  }
  return true;
}

// An ALPH payload for the |width| x |height| plane |alpha|: lossless with each prediction filter, and raw; the
// smallest wins. Never quantized.
bool EncodeAlpha(const uint8_t* alpha, int width, int height, vector<uint8_t>* out) {
  if (!ReserveEncodeBudget(width, height))
    return false;
  const size_t plane = static_cast<size_t>(width) * static_cast<size_t>(height);
  out->assign(1, kAlphaRaw);
  out->insert(out->end(), alpha, alpha + plane);

  vector<uint8_t> filtered(plane);
  for (int filter = WEBP_FILTER_NONE; filter < WEBP_FILTER_LAST; filter++) {
    const uint8_t* src = alpha;
    if (filter != WEBP_FILTER_NONE) {
      if (WebPFilters[filter] == nullptr)
        continue;
      WebPFilters[filter](alpha, width, height, width, filtered.data());
      src = filtered.data();
    }
    WebPConfig config;
    WebPPicture picture;
    if (!WebPConfigInit(&config) || !WebPPictureInit(&picture))
      return false;
    // As libwebp's own alpha encoder at maximum effort: the plane goes in the green channel.
    config.lossless = 1;
    config.exact = 1;
    config.method = 6;
    config.quality = 100;
    config.thread_level = 0;
    picture.use_argb = 1;
    picture.width = width;
    picture.height = height;
    if (!WebPPictureAlloc(&picture))
      return false;
    WebPDispatchAlphaToGreen(src, width, width, height, picture.argb, picture.argb_stride);
    VP8LBitWriter bw;
    bool ok = VP8LBitWriterInit(&bw, plane >> 3) && VP8LEncodeStream(&config, &picture, &bw) && !bw.error;
    WebPPictureFree(&picture);
    if (ok) {
      const uint8_t* stream = VP8LBitWriterFinish(&bw);
      const size_t size = VP8LBitWriterNumBytes(&bw);
      if (!bw.error && 1 + size < out->size()) {
        out->assign(1, static_cast<uint8_t>(kAlphaLossless | filter << 2));
        out->insert(out->end(), stream, stream + size);
      }
    }
    VP8LBitWriterWipeOut(&bw);
  }
  return true;
}

// The file holding one image (an optional ALPH and its bitstream) alone, for decoding it.
bool ImageFile(const OutChunk* alph, const OutChunk& bitstream, int width, int height, vector<uint8_t>* out) {
  vector<OutChunk> chunks;
  if (alph != nullptr)
    chunks.push_back(MakeVp8x(kFlagAlpha, width, height));
  if (alph != nullptr)
    chunks.push_back(*alph);
  chunks.push_back(bitstream);
  return BuildFile(chunks, out);
}

bool DecodeImage(const OutChunk* alph, const OutChunk& bitstream, int width, int height, Rgba* out) {
  vector<uint8_t> file;
  return ImageFile(alph, bitstream, width, height, &file) && Decode(file.data(), file.size(), out);
}

// The size of a VP8 or VP8L bitstream. Always read from a RIFF file: libwebp's detection of bare bitstreams is not
// reliable.
bool BitstreamSize(const OutChunk& bitstream, int* width, int* height) {
  vector<uint8_t> file;
  return BuildFile({ bitstream }, &file) && WebPGetInfo(file.data(), file.size(), width, height);
}

// One image: a VP8L bitstream, or a VP8 bitstream with an optional ALPH before it.
struct Image {
  const Chunk* alph = nullptr;
  const Chunk* bitstream = nullptr;
};

// The chunks to write for |image|. |decoded| is the image already decoded, or null. |still| allows dropping a fully
// opaque alpha plane (an animation frame keeps it: it is blended over the previous frames).
vector<OutChunk> OptimizeImage(const Image& image, const Rgba* decoded, bool still) {
  vector<OutChunk> original;
  if (image.alph != nullptr)
    original.push_back(Copy(*image.alph));
  original.push_back(Copy(*image.bitstream));
  if (GetOptions().fast)
    return original;

  int width, height;
  if (!BitstreamSize(original.back(), &width, &height))
    return original;
  Rgba own;
  if (decoded == nullptr) {
    if (!DecodeImage(image.alph ? &original[0] : nullptr, original.back(), width, height, &own))
      return original;
    decoded = &own;
  }
  if (decoded->width != width || decoded->height != height)
    return original;

  if (image.bitstream->tag == kTagVp8l) {
    OutChunk candidate{ kTagVp8l, {} };
    Rgba check;
    if (!EncodeVp8l(*decoded, &candidate.data) || candidate.data.size() >= image.bitstream->size)
      return original;
    if (!DecodeImage(nullptr, candidate, width, height, &check) || !SameImage(*decoded, check)) {
      LogError("WebP lossless re-encode failed verification, image kept unchanged.");
      return original;
    }
    return { candidate };
  }

  if (image.alph == nullptr)
    return original;
  const size_t plane = static_cast<size_t>(width) * static_cast<size_t>(height);
  vector<uint8_t> alpha(plane);
  for (size_t i = 0; i < plane; i++)
    alpha[i] = decoded->pixels[i * 4 + 3];

  vector<OutChunk> result;
  if (still && std::all_of(alpha.begin(), alpha.end(), [](uint8_t a) { return a == 0xFF; })) {
    result = { original.back() };
  } else {
    OutChunk candidate{ kTagAlph, {} };
    if (!EncodeAlpha(alpha.data(), width, height, &candidate.data) || candidate.data.size() >= image.alph->size)
      return original;
    result = { candidate, original.back() };
  }
  Rgba check;
  if (!DecodeImage(result.size() == 2 ? &result[0] : nullptr, result.back(), width, height, &check) ||
      !SameImage(*decoded, check)) {
    LogError("WebP alpha re-encode failed verification, image kept unchanged.");
    return original;
  }
  return result;
}

bool IsImageTag(uint32_t tag) {
  return tag == kTagVp8 || tag == kTagVp8l;
}

// Which metadata chunks are kept. Unknown chunks never are.
struct KeepRules {
  bool icc, exif, xmp;
};

KeepRules GetKeepRules() {
  const Options& o = GetOptions();
  return { o.keep_icc_profile, o.jpeg.keep_exif, o.keep_xmp };
}

// The payload of an ANMF frame with its image optimized (unknown chunks dropped), or false if the frame is not one
// image.
bool OptimizeFrame(const Chunk& frame, vector<uint8_t>* out) {
  if (frame.size < kAnmfHeaderSize)
    return false;
  vector<Chunk> chunks;
  if (!ParseChunks(frame.data + kAnmfHeaderSize, frame.size - kAnmfHeaderSize, &chunks))
    return false;
  Image image;
  for (const auto& c : chunks) {
    if (c.tag == kTagAlph) {
      if (image.alph != nullptr || image.bitstream != nullptr)
        return false;
      image.alph = &c;
    } else if (IsImageTag(c.tag)) {
      if (image.bitstream != nullptr)
        return false;
      image.bitstream = &c;
    } else if (c.tag == kTagVp8x || c.tag == kTagAnim || c.tag == kTagAnmf) {
      return false;
    }
  }
  if (image.bitstream == nullptr || (image.alph != nullptr && image.bitstream->tag != kTagVp8))
    return false;

  out->assign(frame.data, frame.data + kAnmfHeaderSize);
  for (const auto& o : OptimizeImage(image, nullptr, false))
    AppendChunk(o.tag, o.data.data(), o.data.size(), out);
  return true;
}

// The optimized file, or false to pass the input through.
bool Rewrite(const uint8_t* data, size_t size, vector<uint8_t>* out) {
  const size_t riff_end = static_cast<size_t>(ReadLE32(data + 4)) + 8;
  if (riff_end < kRiffHeaderSize || riff_end > size) {
    VerbosePrint("WebP RIFF size does not match the file, skip.");
    return false;
  }
  vector<Chunk> chunks;
  if (!ParseChunks(data + kRiffHeaderSize, riff_end - kRiffHeaderSize, &chunks) || chunks.empty()) {
    VerbosePrint("WebP chunks are malformed, skip.");
    return false;
  }
  const KeepRules keep = GetKeepRules();

  uint8_t flags = 0;
  int canvas_width = 0, canvas_height = 0;
  bool extended = chunks[0].tag == kTagVp8x;
  if (extended) {
    if (chunks[0].size != kVp8xSize)
      return false;
    flags = chunks[0].data[0];
    canvas_width = static_cast<int>(ReadLE24(chunks[0].data + 4)) + 1;
    canvas_height = static_cast<int>(ReadLE24(chunks[0].data + 7)) + 1;
  } else if (!IsImageTag(chunks[0].tag)) {
    VerbosePrint("WebP has no image, skip.");
    return false;
  }
  const bool animated = flags & kFlagAnimation;

  // Check the layout read-only: a still image is one image, an animation is ANIM and frames.
  Image image;
  bool has_anim = false, has_frame = false;
  int icc = 0, exif = 0, xmp = 0;
  for (size_t i = extended ? 1 : 0; i < chunks.size(); i++) {
    const Chunk& c = chunks[i];
    if (c.tag == kTagVp8x)
      return false;
    if (c.tag == kTagAlph) {
      if (!extended || animated || image.alph != nullptr || image.bitstream != nullptr)
        return false;
      image.alph = &c;
    } else if (IsImageTag(c.tag)) {
      if (animated || image.bitstream != nullptr)
        return false;
      image.bitstream = &c;
    } else if (c.tag == kTagAnim) {
      if (!animated || has_anim)
        return false;
      has_anim = true;
    } else if (c.tag == kTagAnmf) {
      if (!animated)
        return false;
      has_frame = true;
    } else if (c.tag == kTagIccp) {
      icc++;
    } else if (c.tag == kTagExif) {
      exif++;
    } else if (c.tag == kTagXmp) {
      xmp++;
    }
  }
  if (icc > 1 || exif > 1 || xmp > 1)
    return false;
  if (animated ? !(has_anim && has_frame)
               : image.bitstream == nullptr || (image.alph != nullptr && image.bitstream->tag != kTagVp8)) {
    VerbosePrint("WebP layout not supported, skip.");
    return false;
  }

  Rgba original;
  if (!animated) {
    if (!Decode(data, size, &original)) {
      VerbosePrint("WebP cannot be decoded, skip.");
      return false;
    }
    if (extended && (original.width != canvas_width || original.height != canvas_height))
      return false;
  }

  // Build the chunks after VP8X.
  vector<OutChunk> body;
  bool kept_icc = false, kept_exif = false, kept_xmp = false;
  bool has_alph = false;
  uint8_t vp8l_alpha_hint = 0;
  for (size_t i = extended ? 1 : 0; i < chunks.size(); i++) {
    const Chunk& c = chunks[i];
    if (c.tag == kTagAlph) {
      continue;
    } else if (IsImageTag(c.tag)) {
      for (auto& o : OptimizeImage(image, &original, true)) {
        has_alph |= o.tag == kTagAlph;
        // VP8L header: signature byte, then 14 + 14 bits of size, then the alpha_is_used bit.
        if (o.tag == kTagVp8l && o.data.size() >= 5)
          vp8l_alpha_hint = (ReadLE32(o.data.data() + 1) >> 28) & 1;
        body.push_back(std::move(o));
      }
    } else if (c.tag == kTagAnim) {
      body.push_back(Copy(c));
    } else if (c.tag == kTagAnmf) {
      OutChunk frame{ kTagAnmf, {} };
      if (!OptimizeFrame(c, &frame.data)) {
        VerbosePrint("WebP animation frame not supported, skip.");
        return false;
      }
      body.push_back(std::move(frame));
    } else if (c.tag == kTagIccp) {
      if (keep.icc)
        body.push_back(Copy(c));
      kept_icc = keep.icc;
    } else if (c.tag == kTagExif) {
      if (keep.exif)
        body.push_back(Copy(c));
      kept_exif = keep.exif;
    } else if (c.tag == kTagXmp) {
      if (keep.xmp)
        body.push_back(Copy(c));
      kept_xmp = keep.xmp;
    }
  }

  vector<OutChunk> file;
  if (extended) {
    uint8_t new_flags = flags & ~(kFlagIcc | kFlagExif | kFlagXmp);
    if (kept_icc)
      new_flags |= kFlagIcc;
    if (kept_exif)
      new_flags |= kFlagExif;
    if (kept_xmp)
      new_flags |= kFlagXmp;
    const bool vp8 = image.bitstream != nullptr && image.bitstream->tag == kTagVp8;
    if (vp8 && image.alph != nullptr && !has_alph)
      new_flags &= ~kFlagAlpha;
    // The simple container holds one image and nothing else; VP8L carries its own alpha.
    const bool simple = !animated && !kept_icc && !kept_exif && !kept_xmp &&
                        (new_flags & ~kFlagAlpha) == 0 &&
                        (vp8 ? !has_alph : ((new_flags & kFlagAlpha) != 0) == (vp8l_alpha_hint != 0));
    if (!simple)
      file.push_back(MakeVp8x(new_flags, canvas_width, canvas_height));
  }
  for (auto& c : body)
    file.push_back(std::move(c));
  if (!BuildFile(file, out))
    return false;
  // Bytes after the RIFF chunk are not part of the image; keep them.
  out->insert(out->end(), data + riff_end, data + size);

  if (!animated) {
    Rgba result;
    if (!Decode(out->data(), out->size(), &result) || !SameImage(original, result)) {
      LogError("WebP rewrite failed verification, file kept unchanged.");
      return false;
    }
  }
  return true;
}

}  // namespace

bool Webp::IsWebp(const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  return size >= kRiffHeaderSize && memcmp(p, "RIFF", 4) == 0 && memcmp(p + 8, "WEBP", 4) == 0;
}

size_t Webp::Leanify(size_t size_leanified) {
  if (!IsWebp(fp_, size_))
    return Format::Leanify(size_leanified);
  InitLibwebp();
  vector<uint8_t> out;
  if (!Rewrite(fp_, size_, &out) || out.size() >= size_)
    return Format::Leanify(size_leanified);
  memcpy(fp_ - size_leanified, out.data(), out.size());
  return out.size();
}
