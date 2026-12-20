#include "pdf.h"

#include <algorithm>
#include <cstring>
#include <map>
#include <optional>
#include <set>
#include <string_view>
#include <utility>
#include <vector>

#include <zopflipng/lodepng/lodepng.h>

#include "../leanify.h"
#include "../log.h"
#include "jpeg.h"
#include "md5.h"
#include "pdf_linearize.h"
#include "pdf_object.h"
#include "pdf_reader.h"
#include "pdf_writer.h"

const uint8_t Pdf::header_magic[] = { '%', 'P', 'D', 'F', '-' };

namespace {

using pdf::LoadedObject;
using pdf::Object;
using pdf::Type;
using ObjectKey = std::pair<uint32_t, uint16_t>;

// "/Filter/FlateDecode" added to a stream that had no filter.
constexpr size_t kFilterEntryCost = 19;

void CollectRefs(const Object& o, std::vector<ObjectKey>* refs) {
  switch (o.type) {
    case Type::kRef:
      refs->emplace_back(o.num, o.gen);
      break;
    case Type::kArray:
      for (const auto& item : o.array)
        CollectRefs(item, refs);
      break;
    case Type::kDict:
      for (const auto& entry : o.dict)
        CollectRefs(entry.value, refs);
      break;
    default:
      break;
  }
}

using RefMap = std::map<ObjectKey, ObjectKey>;

// Replaces every reference to a merged object with a reference to the object kept in its place.
void MapRefs(Object* o, const RefMap& merged) {
  switch (o->type) {
    case Type::kRef:
      if (auto it = merged.find({ o->num, o->gen }); it != merged.end()) {
        o->num = it->second.first;
        o->gen = it->second.second;
      }
      break;
    case Type::kArray:
      for (auto& item : o->array)
        MapRefs(&item, merged);
      break;
    case Type::kDict:
      for (auto& entry : o->dict)
        MapRefs(&entry.value, merged);
      break;
    default:
      break;
  }
}

void CollectObjr(const Object& o, std::set<ObjectKey>* out) {
  if (o.type == Type::kArray) {
    for (const auto& item : o.array)
      CollectObjr(item, out);
  } else if (o.type == Type::kDict) {
    const Object* type = o.Find("Type");
    const Object* target = o.Find("Obj");
    if (type && type->IsName("OBJR") && target && target->type == Type::kRef)
      out->emplace(target->num, target->gen);
    for (const auto& entry : o.dict)
      CollectObjr(entry.value, out);
  }
}

// Merges identical image streams (same dictionary apart from /Length, same encoded data): every reference goes to
// the lowest-numbered copy. Only images: other streams can have an identity that matters (form field appearances
// that a viewer regenerates in place). Images a structure tree points at (/OBJR) are left alone. Repeated until
// nothing changes, so images whose soft masks were merged can merge too. Returns merged -> kept.
RefMap MergeDuplicateImages(std::map<ObjectKey, LoadedObject>* objects) {
  std::set<ObjectKey> pinned;
  for (const auto& [key, obj] : *objects)
    CollectObjr(obj.value, &pinned);
  RefMap merged;
  for (int pass = 0; pass < 8; pass++) {
    // Candidates grouped by a cheap signature; equality is always checked in full.
    std::map<std::pair<std::string, size_t>, std::vector<ObjectKey>> groups;
    RefMap round;
    for (const auto& [key, obj] : *objects) {
      const Object* subtype = obj.value.Find("Subtype");
      if (!obj.is_stream || !subtype || !subtype->IsName("Image") || pinned.count(key))
        continue;
      Object dict = obj.value;
      dict.Erase("Length");
      std::string signature;
      pdf::Serialize(dict, &signature);
      auto& group = groups[{ signature, obj.size }];
      for (const ObjectKey& other : group) {
        const LoadedObject& kept = objects->at(other);
        if (obj.size == 0 || memcmp(kept.data, obj.data, obj.size) == 0) {
          round[key] = other;
          break;
        }
      }
      if (!round.count(key))
        group.push_back(key);
    }
    if (round.empty())
      break;
    for (const auto& [from, to] : round)
      objects->erase(from);
    for (auto& [key, obj] : *objects)
      MapRefs(&obj.value, round);
    // Earlier merges that pointed at an object merged now follow it.
    for (auto& [from, to] : merged)
      if (auto it = round.find(to); it != round.end())
        to = it->second;
    merged.insert(round.begin(), round.end());
  }
  return merged;
}

// Whether |o| (or a direct object inside it) is part of a digital signature or of usage rights, which cover the
// file's exact bytes: any rewrite invalidates them.
bool HasSignature(const Object& o) {
  if (o.type == Type::kArray) {
    for (const auto& item : o.array)
      if (HasSignature(item))
        return true;
    return false;
  }
  if (o.type != Type::kDict)
    return false;
  if (o.Find("ByteRange") || o.Find("Perms"))
    return true;
  for (const char* key : { "Type", "FT" }) {
    const Object* v = o.Find(key);
    if (v && (v->IsName("Sig") || v->IsName("DocTimeStamp")))
      return true;
  }
  if (const Object* flags = o.Find("SigFlags"); flags && !(flags->type == Type::kNumber && flags->text == "0"))
    return true;
  for (const auto& entry : o.dict)
    if (HasSignature(entry.value))
      return true;
  return false;
}

bool IsName(const Object* o, std::string_view name) {
  return o && o->IsName(name);
}

// XMP metadata stays uncompressed so that tools scanning files for it still find it (and PDF/A requires it).
bool IsMetadata(const Object& dict) {
  return IsName(dict.Find("Type"), "Metadata") || IsName(dict.Find("Subtype"), "XML");
}

bool SameEntry(const Object& a, const Object& b, std::string_view key) {
  const Object* x = a.Find(key);
  const Object* y = b.Find(key);
  return (!x && !y) || (x && y && pdf::Equal(*x, *y));
}

bool IsAsciiFilter(const std::string& f) {
  return f == "ASCIIHexDecode" || f == "ASCII85Decode";
}

// A stream with its leading ASCII and Flate layers (if any) removed: what that layer decodes to, and what remains.
// /DecodeParms of an LZW layer as they apply to the same data under Flate: without /EarlyChange (null if nothing
// else is left).
Object FlateParmsFromLzw(const Object& parms) {
  Object p = parms;
  if (p.type == Type::kDict) {
    p.Erase("EarlyChange");
    if (p.dict.empty())
      p = Object();
  }
  return p;
}

// Decodes an /LZWDecode layer with its /DecodeParms (only /EarlyChange matters here; a predictor stays), charging the
// decompression budget.
bool DecodeLzwLayer(const Object& parms, const uint8_t* data, size_t size, std::vector<uint8_t>* out) {
  uint64_t early = 1;
  if (parms.type == Type::kDict) {
    if (const Object* e = parms.Find("EarlyChange"); e && (!e->GetUInt(&early) || early > 1))
      return false;
  } else if (parms.type != Type::kNull) {
    return false;
  }
  return pdf::DecodeLzw(data, size, early == 1, size_t{ 1 } << 28, out) && ReserveDecompressBudget(out->size());
}

struct StreamLayers {
  bool flate = false;  // the first layer after the ASCII ones was decompressed (Flate, or LZW read as Flate)
  Object flate_parms;  // its /DecodeParms: null if none, or once its predictor was undone
  std::vector<std::string> filters;
  std::vector<Object> parms;
  MallocBuffer inflated;
  std::vector<uint8_t> ascii;
  std::vector<uint8_t> lzw;
  std::vector<uint8_t> unpredicted;
  const uint8_t* data = nullptr;
  size_t size = 0;
};

bool Peel(const LoadedObject& o, StreamLayers* s) {
  if (!pdf::GetFilters(o.value, &s->filters, &s->parms))
    return false;
  s->data = o.data;
  s->size = o.size;
  // ASCII layers (which may have been removed), then the leading Flate layer.
  while (!s->filters.empty() && IsAsciiFilter(s->filters[0])) {
    std::vector<uint8_t> decoded;
    if (s->parms[0].type != Type::kNull || !pdf::DecodeAscii(s->filters[0], s->data, s->size, &decoded))
      return false;
    s->ascii = std::move(decoded);
    s->data = s->ascii.data();
    s->size = s->ascii.size();
    s->filters.erase(s->filters.begin());
    s->parms.erase(s->parms.begin());
  }
  if (s->filters.empty())
    return true;
  // Compressed data that doesn't decode stays a layer of its own: then the bytes in front of it must be identical.
  if (s->filters[0] == "FlateDecode") {
    if (!Inflate(s->data, s->size, /*zlib=*/true, &s->inflated))
      return true;
    s->flate_parms = s->parms[0];
    s->data = s->inflated.get();
    s->size = s->inflated.size;
  } else if (s->filters[0] == "LZWDecode") {
    if (!DecodeLzwLayer(s->parms[0], s->data, s->size, &s->lzw))
      return true;
    s->flate_parms = FlateParmsFromLzw(s->parms[0]);
    s->data = s->lzw.data();
    s->size = s->lzw.size();
  } else {
    return true;
  }
  s->flate = true;
  s->filters.erase(s->filters.begin());
  s->parms.erase(s->parms.begin());
  // Undo the predictor too, so that images whose predictor was changed compare by their pixel bytes. If it can't be
  // undone, the predicted bytes and the parameters themselves must match.
  if (s->flate_parms.type != Type::kNull) {
    std::vector<uint8_t> raw(s->data, s->data + s->size);
    if (pdf::Unpredict(s->flate_parms, &raw)) {
      s->unpredicted = std::move(raw);
      s->data = s->unpredicted.data();
      s->size = s->unpredicted.size();
      s->flate_parms = Object();
    }
  }
  return true;
}

// Whether two streams decode to the same data. Only the leading ASCII layers (removed) and the compression layer after
// them may differ (Flate recompressed, LZW turned into Flate, Flate added to a stream that had none, predictor
// changed), and a JPEG may be re-encoded; everything else must be identical. The data are compared after inflating with
// lodepng's decoder, independent of the zopfli code that produced them.
bool SameStream(const LoadedObject& a, const LoadedObject& b) {
  Object da = a.value, db = b.value;
  for (const char* key : { "Length", "Filter", "DecodeParms" }) {
    da.Erase(key);
    db.Erase(key);
  }
  if (!pdf::Equal(da, db))
    return false;
  // Copied unchanged.
  if (SameEntry(a.value, b.value, "Filter") && SameEntry(a.value, b.value, "DecodeParms") && a.size == b.size &&
      (a.size == 0 || memcmp(a.data, b.data, a.size) == 0))
    return true;
  StreamLayers x, y;
  if (!Peel(a, &x) || !Peel(b, &y))
    return false;
  if (x.filters != y.filters || x.parms.size() != y.parms.size() || !pdf::Equal(x.flate_parms, y.flate_parms))
    return false;
  for (size_t i = 0; i < x.parms.size(); i++)
    if (!pdf::Equal(x.parms[i], y.parms[i]))
      return false;
  if (x.size == y.size && (x.size == 0 || memcmp(x.data, y.data, x.size) == 0))
    return true;
  // A re-encoded JPEG: same image, compared by DCT coefficients and marker segments.
  return x.filters.size() == 1 && x.filters[0] == "DCTDecode" && SameJpegContent(x.data, x.size, y.data, y.size);
}

// An embedded file whose content was optimized: what the output must hold for it (dictionary with the new
// /Params /Size and /CheckSum and without /Filter /DecodeParms, and the decoded content), for Verify.
using Replaced = std::map<ObjectKey, LoadedObject>;

// The PDF string of an MD5 digest.
Object Md5String(const uint8_t* data, size_t size) {
  const auto digest = Md5(data, size);
  Object s;
  s.type = Type::kString;
  s.text.assign(digest.begin(), digest.end());
  return s;
}

// Finds file specifications in |o| (/EF dictionaries) and records the embedded file streams they point to, named
// after /UF (unless it is UTF-16) or /F.
void CollectEmbeddedFiles(const Object& o, const std::map<ObjectKey, LoadedObject>& objects,
                          std::map<ObjectKey, std::string>* out) {
  if (o.type == Type::kArray) {
    for (const auto& item : o.array)
      CollectEmbeddedFiles(item, objects, out);
    return;
  }
  if (o.type != Type::kDict)
    return;
  for (const auto& entry : o.dict)
    CollectEmbeddedFiles(entry.value, objects, out);
  const Object* ef = o.Find("EF");
  if (!ef || ef->type != Type::kDict)
    return;
  std::string name;
  const Object* uf = o.Find("UF");
  const Object* f = o.Find("F");
  if (uf && uf->type == Type::kString && !(uf->text.size() >= 2 && static_cast<uint8_t>(uf->text[0]) == 0xFE &&
                                           static_cast<uint8_t>(uf->text[1]) == 0xFF))
    name = uf->text;
  else if (f && f->type == Type::kString)
    name = f->text;
  for (const auto& entry : ef->dict) {
    if (entry.value.type != Type::kRef)
      continue;
    const ObjectKey key{ entry.value.num, entry.value.gen };
    if (auto it = objects.find(key); it != objects.end() && it->second.is_stream)
      out->emplace(key, name);
  }
}

// Whether |replaced| (see OptimizeEmbeddedFile) differs from the original dictionary only in /Params /Size and
// /CheckSum, present where they were, and correct for its content.
bool SameEmbeddedFileDict(const Object& original, const LoadedObject& replaced) {
  Object a = original, b = replaced.value;
  for (const char* key : { "Length", "Filter", "DecodeParms" }) {
    a.Erase(key);
    b.Erase(key);
  }
  if (Object* params = a.Find("Params")) {
    if (params->type != Type::kDict)
      return false;
    if (params->Find("Size"))
      params->Set("Size", Object::Number(replaced.size));
    if (params->Find("CheckSum"))
      params->Set("CheckSum", Md5String(replaced.data, replaced.size));
  }
  return pdf::Equal(a, b);
}

// Re-reads |out| and checks that it holds exactly |objects| (by value, streams by decoded data), |trailer| and
// |version|, and |in_use| objects in all (the writer's own object streams, xref streams, hint stream included).
//
// |objects| are the objects as read from the input, before identical images were merged. |moved| maps an object to
// where the output has it: the object it was merged into, its new number in a linearized file, or both; objects it
// doesn't list keep their number. Every original object must be found there, with the same value once references
// are mapped the same way. This checks the merges and the renumbering themselves, not only the writer.
//
// |replaced| holds the embedded files whose content was optimized: for those the output must hold that content, and
// the dictionary may differ from the original only in /Params /Size and /CheckSum, which must describe it.
bool Verify(const std::string& out, const std::string& version, const Object& trailer,
            const std::map<ObjectKey, LoadedObject>& objects, const RefMap& moved, const Replaced& replaced,
            size_t in_use, std::string* reason) {
  pdf::Reader r(reinterpret_cast<const uint8_t*>(out.data()), out.size());
  if (!r.Open()) {
    *reason = "output does not parse: " + r.error();
    return false;
  }
  Object expected_trailer = trailer;
  MapRefs(&expected_trailer, moved);
  if (r.version() != version || !pdf::Equal(r.trailer(), expected_trailer)) {
    *reason = "header or trailer differs";
    return false;
  }
  if (r.InUseCount() != in_use) {
    *reason = "object count differs";
    return false;
  }
  for (const auto& [key, input] : objects) {
    const auto target = moved.count(key) ? moved.at(key) : key;
    LoadedObject original = input;
    if (auto it = replaced.find(key); it != replaced.end()) {
      if (!SameEmbeddedFileDict(input.value, it->second)) {
        *reason = "object " + std::to_string(key.first) + " differs";
        return false;
      }
      original = it->second;
    }
    MapRefs(&original.value, moved);
    LoadedObject got;
    bool found = false;
    if (!r.Load(target.first, target.second, &got, &found) || !found || got.is_stream != original.is_stream) {
      *reason = "object " + std::to_string(key.first) + " missing";
      return false;
    }
    if (original.is_stream ? !SameStream(original, got) : !pdf::Equal(original.value, got.value)) {
      *reason = "object " + std::to_string(key.first) + " differs";
      return false;
    }
  }
  return true;
}

// "1.7" -> 17. -1 if it isn't "digit.digit".
int VersionNumber(std::string_view v) {
  if (v.size() != 3 || v[1] != '.' || v[0] < '0' || v[0] > '9' || v[2] < '0' || v[2] > '9')
    return -1;
  return (v[0] - '0') * 10 + (v[2] - '0');
}

// Whether the document's XMP metadata claims PDF/A-1 (which forbids object streams). Undecodable metadata, or a
// pdfaid:part that can't be read, counts as a claim.
bool MayBePdfA1(const Object& catalog, const std::map<ObjectKey, LoadedObject>& objects) {
  const Object* ref = catalog.Find("Metadata");
  if (!ref)
    return false;
  if (ref->type != Type::kRef)
    return true;
  auto it = objects.find({ ref->num, ref->gen });
  if (it == objects.end())
    return false;
  if (!it->second.is_stream)
    return true;
  std::vector<uint8_t> xmp;
  if (!pdf::DecodeStream(it->second.value, it->second.data, it->second.size, &xmp))
    return true;
  const std::string_view text(reinterpret_cast<const char*>(xmp.data()), xmp.size());
  for (size_t pos = text.find("pdfaid:part"); pos != std::string_view::npos;
       pos = text.find("pdfaid:part", pos + 1)) {
    size_t p = pos + 11;
    // pdfaid:part="1" or <pdfaid:part>1</pdfaid:part>
    while (p < text.size() && (text[p] == '=' || text[p] == '"' || text[p] == '\'' || text[p] == '>' ||
                               pdf::IsWhitespace(static_cast<uint8_t>(text[p]))))
      p++;
    if (p >= text.size() || text[p] < '0' || text[p] > '9' || text[p] == '1')
      return true;
  }
  return false;
}

std::vector<uint8_t> ZopfliZlibVector(const uint8_t* data, size_t size) {
  MallocBuffer z = ZopfliZlib(data, size);
  return std::vector<uint8_t>(z.get(), z.get() + z.size);
}

// Size of |data| deflated by lodepng: a quick estimate to rank candidates before the slow zopfli run.
size_t QuickDeflateSize(const std::vector<uint8_t>& data) {
  unsigned char* out = nullptr;
  size_t out_size = 0;
  LodePNGCompressSettings settings = lodepng_default_compress_settings;
  const unsigned error = lodepng_zlib_compress(&out, &out_size, data.data(), data.size(), &settings);
  free(out);
  return error ? SIZE_MAX : out_size;
}

// PNG predictor 15 (a filter type chosen per row, by the usual minimum-sum-of-absolute-differences heuristic) with
// |bpp| bytes per pixel and |row| bytes per row.
std::vector<uint8_t> PngPredict(const std::vector<uint8_t>& raw, size_t bpp, size_t row) {
  std::vector<uint8_t> out;
  out.reserve(raw.size() + raw.size() / row);
  std::vector<uint8_t> zero(row, 0), candidate(row);
  for (size_t r = 0; r < raw.size() / row; r++) {
    const uint8_t* cur = &raw[r * row];
    const uint8_t* prev = r ? &raw[(r - 1) * row] : zero.data();
    int best_type = 0;
    uint64_t best_cost = UINT64_MAX;
    for (int type = 0; type < 5; type++) {
      uint64_t cost = 0;
      for (size_t i = 0; i < row; i++) {
        const int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
        int pred = 0;
        if (type == 1) {
          pred = a;
        } else if (type == 2) {
          pred = b;
        } else if (type == 3) {
          pred = (a + b) / 2;
        } else if (type == 4) {
          const int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
          pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
        }
        const int8_t v = static_cast<int8_t>(cur[i] - pred);
        cost += v < 0 ? -v : v;
      }
      if (cost < best_cost) {
        best_cost = cost;
        best_type = type;
      }
    }
    out.push_back(static_cast<uint8_t>(best_type));
    for (size_t i = 0; i < row; i++) {
      const int a = i >= bpp ? cur[i - bpp] : 0, b = prev[i], c = i >= bpp ? prev[i - bpp] : 0;
      int pred = 0;
      if (best_type == 1) {
        pred = a;
      } else if (best_type == 2) {
        pred = b;
      } else if (best_type == 3) {
        pred = (a + b) / 2;
      } else if (best_type == 4) {
        const int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
        pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
      }
      out.push_back(static_cast<uint8_t>(cur[i] - pred));
    }
  }
  return out;
}

// For an 8-bit image whose single Flate layer decodes to |data|: tries no predictor and PNG prediction on the pixel
// bytes and keeps the smallest (ranked by a quick deflate). Returns the new /DecodeParms (null for none) and replaces
// |data| when another predictor wins; nullopt to keep the current one. Readers undo a predictor from /DecodeParms
// alone, so any parameters whose rows tile the data give back the same bytes: the verifier checks exactly that.
std::optional<Object> ChooseImagePredictor(const Object& dict, const Object& parms, MallocBuffer* data) {
  const Object* subtype = dict.Find("Subtype");
  const Object* bpc = dict.Find("BitsPerComponent");
  uint64_t width = 0, height = 0;
  if (!subtype || !subtype->IsName("Image") || !bpc || bpc->text != "8" || !dict.Find("Width") ||
      !dict.Find("Width")->GetUInt(&width) || !dict.Find("Height") || !dict.Find("Height")->GetUInt(&height) ||
      width == 0 || height == 0 || width > (1u << 20) || height > (1u << 20))
    return std::nullopt;
  std::vector<uint8_t> raw(data->get(), data->get() + data->size);
  if (!pdf::Unpredict(parms, &raw) || raw.size() % (width * height) != 0)
    return std::nullopt;
  const uint64_t colors = raw.size() / (width * height);
  if (colors == 0 || colors > 4)
    return std::nullopt;
  const size_t row = static_cast<size_t>(width * colors);

  std::vector<uint8_t> current(data->get(), data->get() + data->size);
  const size_t current_size = QuickDeflateSize(current);
  const size_t none_size = parms.type == Type::kNull ? current_size : QuickDeflateSize(raw);
  std::vector<uint8_t> png = PngPredict(raw, static_cast<size_t>(colors), row);
  const size_t png_size = QuickDeflateSize(png);

  Object result;
  const std::vector<uint8_t>* chosen = nullptr;
  if (png_size + 40 < std::min(current_size, none_size)) {  // "/DecodeParms<<...>>" costs up to ~40 bytes
    result.type = Type::kDict;
    result.Set("Predictor", Object::Number(15));
    if (colors != 1)
      result.Set("Colors", Object::Number(colors));
    result.Set("Columns", Object::Number(width));
    chosen = &png;
  } else if (parms.type != Type::kNull && none_size < current_size) {
    chosen = &raw;
  } else {
    return std::nullopt;
  }
  MallocBuffer replaced{ std::unique_ptr<uint8_t[], FreeDeleter>(static_cast<uint8_t*>(malloc(chosen->size()))),
                         chosen->size() };
  if (!replaced.get())
    return std::nullopt;
  memcpy(replaced.get(), chosen->data(), chosen->size());
  *data = std::move(replaced);
  return result;
}

// Buffers the output objects point into. Moving a vector or MallocBuffer keeps its heap buffer, so the pointers stay
// valid while these grow.
struct StreamStore {
  std::vector<MallocBuffer> malloced;
  std::vector<std::vector<uint8_t>> owned;
};

MallocBuffer ToMalloc(const uint8_t* data, size_t size) {
  MallocBuffer b{ std::unique_ptr<uint8_t[], FreeDeleter>(static_cast<uint8_t*>(malloc(size ? size : 1))), size };
  if (b.get() && size)
    memcpy(b.get(), data, size);
  return b;
}


// Runs an embedded file's content (no filter, or one Flate/LZW layer without a predictor; |data| is past any ASCII
// layers) through LeanifyFile and stores it Flate-compressed (when that's smaller), with /Params /Size and /CheckSum
// updated if they were present. False, leaving |o| alone, when it doesn't apply or saves nothing.
bool OptimizeEmbeddedFile(const LoadedObject& obj, const std::vector<std::string>& filters,
                          const std::vector<Object>& parms, const uint8_t* data, size_t size, const std::string& name,
                          int depth, pdf::OutObject* o, StreamStore* store, Replaced* replaced) {
  const Object* params = obj.value.Find("Params");
  if (params && params->type != Type::kDict)
    return false;
  const Object* checksum = params ? params->Find("CheckSum") : nullptr;
  const Object* size_entry = params ? params->Find("Size") : nullptr;
  if ((checksum && (checksum->type != Type::kString || checksum->text.size() != 16)) ||
      (size_entry && !size_entry->IsInteger()))
    return false;

  MallocBuffer content;
  if (filters.empty()) {
    content = ToMalloc(data, size);
  } else if (filters.size() == 1 && filters[0] == "FlateDecode" && parms[0].type == Type::kNull) {
    if (!Inflate(data, size, /*zlib=*/true, &content))
      return false;
  } else if (filters.size() == 1 && filters[0] == "LZWDecode" && FlateParmsFromLzw(parms[0]).type == Type::kNull) {
    std::vector<uint8_t> decoded;
    if (!DecodeLzwLayer(parms[0], data, size, &decoded))
      return false;
    content = ToMalloc(decoded.data(), decoded.size());
  } else {
    return false;
  }
  if (!content.get() || content.size == 0)
    return false;
  const size_t new_size = LeanifyFile(content.get(), content.size, 0, name, depth + 1);
  if (new_size == 0 || new_size >= content.size)
    return false;
  content.size = new_size;

  MallocBuffer z = ZopfliZlib(content.get(), content.size);
  const bool flate = z.size + kFilterEntryCost < content.size;
  const size_t stored = flate ? z.size : content.size;
  if (stored >= obj.size)
    return false;

  o->value = obj.value;
  if (params) {
    Object p = *params;
    if (size_entry)
      p.Set("Size", Object::Number(content.size));
    if (checksum)
      p.Set("CheckSum", Md5String(content.get(), content.size));
    o->value.Set("Params", p);
  }
  o->value.Erase("DecodeParms");
  LoadedObject expected;
  expected.value = o->value;
  expected.value.Erase("Filter");
  expected.is_stream = true;
  expected.data = content.get();
  expected.size = content.size;
  if (flate) {
    o->value.Set("Filter", Object::Name("FlateDecode"));
    store->malloced.push_back(std::move(z));
  } else {
    o->value.Erase("Filter");
  }
  store->malloced.push_back(std::move(content));
  o->data = flate ? store->malloced[store->malloced.size() - 2].get() : store->malloced.back().get();
  o->size = stored;
  o->value.Set("Length", Object::Number(stored));
  (*replaced)[{ o->num, o->gen }] = std::move(expected);
  return true;
}

// Re-encodes a stream's data where that is lossless and smaller, updating /Filter, /DecodeParms and /Length:
// ASCIIHex / ASCII85 layers in front are removed (binary data is fine in PDF), then a JPEG (/DCTDecode alone) is
// re-encoded keeping every marker, a leading Flate layer is recompressed with zopfli, or a stream without filters is
// compressed. Streams whose data is in another file (/F) and XMP metadata (kept readable) are not compressed.
// |embedded_name|: for an embedded file to optimize, its name (may be empty); null otherwise.
void OptimizeStream(const LoadedObject& obj, int version, bool can_recurse, int depth,
                    const std::string* embedded_name, pdf::OutObject* o, StreamStore* store, Replaced* replaced) {
  std::vector<std::string> filters;
  std::vector<Object> parms;
  if (obj.size == 0 || obj.value.Find("F") || !pdf::GetFilters(obj.value, &filters, &parms))
    return;
  const uint8_t* data = obj.data;
  size_t size = obj.size;
  bool changed = false;
  while (!filters.empty() && IsAsciiFilter(filters[0]) && parms[0].type == Type::kNull) {
    std::vector<uint8_t> decoded;
    if (!pdf::DecodeAscii(filters[0], data, size, &decoded))
      break;
    store->owned.push_back(std::move(decoded));
    data = store->owned.back().data();
    size = store->owned.back().size();
    filters.erase(filters.begin());
    parms.erase(parms.begin());
    changed = true;
  }

  if (embedded_name && can_recurse &&
      OptimizeEmbeddedFile(obj, filters, parms, data, size, *embedded_name, depth, o, store, replaced))
    return;

  size_t overhead = 0;  // dictionary bytes a change adds
  if (filters.size() == 1 && filters[0] == "DCTDecode" && can_recurse) {
    // Embedded JPEG: lossless re-encode, every marker kept (Adobe APP14 decides the color transform). Progressive
    // JPEG needs PDF 1.3.
    std::vector<uint8_t> jpeg;
    if (RecompressJpegKeepMarkers(data, size, version >= 13, &jpeg)) {
      store->owned.push_back(std::move(jpeg));
      data = store->owned.back().data();
      size = store->owned.back().size();
      changed = true;
    }
  } else if (!filters.empty() && (filters[0] == "FlateDecode" || filters[0] == "LZWDecode")) {
    // LZW becomes Flate: same predictors, smaller and decoded everywhere.
    const bool lzw = filters[0] == "LZWDecode";
    MallocBuffer raw;
    bool decoded = false;
    Object layer_parms = parms[0];
    if (lzw) {
      std::vector<uint8_t> d;
      if (DecodeLzwLayer(parms[0], data, size, &d)) {
        raw = ToMalloc(d.data(), d.size());
        decoded = raw.get() != nullptr;
        layer_parms = FlateParmsFromLzw(parms[0]);
      }
    } else {
      decoded = Inflate(data, size, /*zlib=*/true, &raw);
    }
    if (decoded) {
      std::optional<Object> new_parms;
      if (filters.size() == 1)
        new_parms = ChooseImagePredictor(obj.value, layer_parms, &raw);
      MallocBuffer z = ZopfliZlib(raw.get(), raw.size);
      // New predictor parameters only come with the data predicted for them.
      size_t parms_cost = 0;
      if (new_parms && new_parms->type == Type::kDict) {
        std::string serialized;
        pdf::Serialize(*new_parms, &serialized);
        parms_cost = serialized.size() + 12;  // "/DecodeParms"
      }
      if (z.size + parms_cost < size) {
        if (lzw) {
          filters[0] = "FlateDecode";
          parms[0] = layer_parms;
        }
        if (new_parms)
          parms[0] = *new_parms;
        overhead = parms_cost;
        store->malloced.push_back(std::move(z));
        data = store->malloced.back().get();
        size = store->malloced.back().size;
        changed = true;
      }
    } else {
      VerbosePrint("PDF: object ", o->num, ": ", filters[0], " data does not decode, kept as is.");
    }
  } else if (filters.empty() && !obj.value.Find("DecodeParms") && !IsMetadata(obj.value)) {
    MallocBuffer z = ZopfliZlib(data, size);
    if (z.size + kFilterEntryCost < size) {
      store->malloced.push_back(std::move(z));
      data = store->malloced.back().get();
      size = store->malloced.back().size;
      filters = { "FlateDecode" };
      parms = { Object() };
      overhead = kFilterEntryCost;
      changed = true;
    }
  }
  if (!changed || size + overhead >= obj.size)
    return;

  bool any_parms = false;
  for (const auto& p : parms)
    any_parms = any_parms || p.type != Type::kNull;
  if (filters.empty()) {
    o->value.Erase("Filter");
  } else if (filters.size() == 1) {
    o->value.Set("Filter", Object::Name(filters[0]));
  } else {
    Object list;
    list.type = Type::kArray;
    for (const auto& f : filters)
      list.array.push_back(Object::Name(f));
    o->value.Set("Filter", list);
  }
  if (!any_parms) {
    o->value.Erase("DecodeParms");
  } else if (parms.size() == 1) {
    o->value.Set("DecodeParms", parms[0]);
  } else {
    Object list;
    list.type = Type::kArray;
    list.array = parms;
    o->value.Set("DecodeParms", list);
  }
  o->data = data;
  o->size = size;
  o->value.Set("Length", Object::Number(size));
}

}  // namespace

bool Pdf::Rewrite(std::string* out) const {
  pdf::Reader reader(fp_, size_);
  if (!reader.Open()) {
    VerbosePrint("PDF not rewritten (", reader.error(), ").");
    return false;
  }
  // keep: a linearized file stays linearized. always: every file is linearized (one that can't be is still rewritten
  // if it wasn't linearized to begin with).
  const auto linearize_mode = GetOptions().pdf.linearize;
  bool linearize = linearize_mode == Options::Pdf::Linearize::kAlways ||
                   (linearize_mode == Options::Pdf::Linearize::kKeep && reader.linearized());
  // A signature anywhere, even in an old revision the rewrite would drop.
  if (std::string_view(reinterpret_cast<const char*>(fp_), size_).find("/ByteRange") != std::string_view::npos) {
    VerbosePrint("PDF is signed, not rewritten.");
    return false;
  }

  // Every object reachable from the trailer. References to free or missing objects read as null and stay as they are.
  std::map<ObjectKey, LoadedObject> objects;
  std::set<ObjectKey> missing;
  std::vector<ObjectKey> pending;
  CollectRefs(reader.trailer(), &pending);
  while (!pending.empty()) {
    const ObjectKey key = pending.back();
    pending.pop_back();
    if (objects.count(key) || missing.count(key))
      continue;
    LoadedObject obj;
    bool found = false;
    if (!reader.Load(key.first, key.second, &obj, &found)) {
      VerbosePrint("PDF not rewritten (", reader.error(), ").");
      return false;
    }
    if (!found) {
      missing.insert(key);
      continue;
    }
    if (HasSignature(obj.value)) {
      VerbosePrint("PDF is signed, not rewritten.");
      return false;
    }
    const Object* type = obj.value.Find("Type");
    if (obj.is_stream && (IsName(type, "XRef") || IsName(type, "ObjStm"))) {
      VerbosePrint("PDF not rewritten (cross-reference data referenced as an object).");
      return false;
    }
    CollectRefs(obj.value, &pending);
    objects.emplace(key, std::move(obj));
  }
  const Object* root = reader.trailer().Find("Root");
  if (!objects.count({ root->num, root->gen })) {
    VerbosePrint("PDF not rewritten (no document catalog).");
    return false;
  }
  if (HasSignature(reader.trailer())) {
    VerbosePrint("PDF is signed, not rewritten.");
    return false;
  }

  // The originals stay for verification; |objects| becomes what is written.
  const std::map<ObjectKey, LoadedObject> originals = objects;
  RefMap merged;
  if (!GetOptions().fast)
    merged = MergeDuplicateImages(&objects);
  Object trailer = reader.trailer();
  MapRefs(&trailer, merged);
  if (!merged.empty())
    VerbosePrint("PDF: ", merged.size(), " duplicate image(s) merged.");

  const Object& catalog = objects.at({ root->num, root->gen }).value;
  int version = VersionNumber(reader.version());
  if (const Object* v = catalog.Find("Version"); v && v->type == Type::kName)
    version = std::max(version, VersionNumber(v->text));

  std::vector<pdf::OutObject> out_objects;
  // Embedded files (the streams file specifications point to with /EF), with the name to give LeanifyFile.
  std::map<ObjectKey, std::string> embedded;
  if (GetOptions().pdf.process_embedded_files && !GetOptions().fast) {
    for (const auto& [key, obj] : objects)
      CollectEmbeddedFiles(obj.value, objects, &embedded);
    for (const auto& [key, obj] : objects)
      if (obj.is_stream && IsName(obj.value.Find("Type"), "EmbeddedFile"))
        embedded.emplace(key, "");
  }
  Replaced replaced;
  StreamStore store;
  for (const auto& [key, obj] : objects) {
    pdf::OutObject o;
    o.num = key.first;
    o.gen = key.second;
    o.value = obj.value;
    o.is_stream = obj.is_stream;
    o.data = obj.data;
    o.size = obj.size;
    if (obj.is_stream && !GetOptions().fast)
      OptimizeStream(obj, version, CanRecurse(), depth_, embedded.count(key) ? &embedded.at(key) : nullptr, &o,
                     &store, &replaced);
    out_objects.push_back(std::move(o));
  }

  // Object streams + xref stream (PDF 1.5): only where the file already claims 1.5 (header or catalog /Version), not
  // for PDF/A-1, and not in fast mode (they need compression).
  bool compact = !GetOptions().fast && version >= 15 && !MayBePdfA1(catalog, objects);
  // The trailer becomes the xref stream's dictionary: its own keys must not clash with the stream's.
  for (const char* key : { "Type", "W", "Index", "Filter", "DecodeParms", "Length", "F", "FFilter", "FDecodeParms",
                           "DL", "N", "First", "Extends" })
    if (trailer.Find(key))
      compact = false;
  RefMap moved = merged;
  size_t added = 0;
  pdf::LinearizeOptions lin_options;
  lin_options.compress = GetOptions().fast ? nullptr : ZopfliZlibVector;
  std::map<ObjectKey, ObjectKey> renumber;
  if (linearize) {
    // Linearizing renumbers every object; a reference to a missing object could then hit an existing one.
    std::string why = "references to missing objects";
    if (!missing.empty() ||
        !pdf::WriteLinearized(reader.version(), out_objects, trailer, lin_options, out, &renumber, &added, &why)) {
      if (reader.linearized()) {
        VerbosePrint("PDF is linearized, not rewritten (", why, ").");
        return false;
      }
      VerbosePrint("PDF: not linearized (", why, ").");
      linearize = false;
    }
  }
  if (linearize) {
    if (compact) {
      lin_options.object_streams = true;
      std::string packed;
      std::map<ObjectKey, ObjectKey> packed_renumber;
      size_t packed_added = 0;
      std::string why;
      if (pdf::WriteLinearized(reader.version(), out_objects, trailer, lin_options, &packed, &packed_renumber,
                               &packed_added, &why) &&
          packed.size() < out->size()) {
        *out = std::move(packed);
        renumber = std::move(packed_renumber);
        added = packed_added;
      }
    }
    for (const auto& [key, obj] : originals)
      moved[key] = renumber.at(merged.count(key) ? merged.at(key) : key);
    if (out->size() >= size_) {
      VerbosePrint("PDF: linearized result is not smaller, not rewritten.");
      return false;
    }
  } else {
    const std::vector<size_t> layout = pdf::LayoutByNumber(out_objects);
    *out = pdf::Write(reader.version(), out_objects, layout, trailer);
    added = 0;
  }
  if (compact && !linearize) {
    const std::vector<size_t> layout = pdf::LayoutByNumber(out_objects);
    uint32_t max_num = 0;
    for (const auto& [key, obj] : originals)
      max_num = std::max(max_num, key.first);
    for (const auto& key : missing)
      max_num = std::max(max_num, key.first);
    if (max_num < UINT32_MAX - 1000000) {
      pdf::CompactOptions compact_options;
      compact_options.first_new_num = max_num + 1;
      compact_options.compress = ZopfliZlibVector;
      size_t compact_added = 0;
      std::string packed = pdf::WriteCompact(reader.version(), out_objects, layout, trailer,
                                             compact_options, &compact_added);
      if (packed.size() < out->size()) {
        *out = std::move(packed);
        added = compact_added;
      }
    }
  }
  if (out->size() >= size_)
    return false;

  // The check decodes every changed stream again, of the input and of the output: it has a budget of its own, or a
  // large file that used up its budget while being optimized would fail it.
  DecompressBudgetScope check_budget(size_, 2);
  std::string reason;
  if (!Verify(*out, reader.version(), reader.trailer(), originals, moved, replaced,
              originals.size() - merged.size() + added, &reason) ||
      (linearize && !pdf::CheckLinearization(*out, &reason))) {
    LogError("PDF rewrite failed verification (", reason, "), file left unchanged.");
    ReportVerificationFailure();
    return false;
  }
  return true;
}

size_t Pdf::Leanify(size_t size_leanified /*= 0*/) {
  std::string out;
  if (!Rewrite(&out) || out.size() >= size_)
    return Format::Leanify(size_leanified);
  fp_ -= size_leanified;
  memcpy(fp_, out.data(), out.size());
  size_ = out.size();
  return size_;
}
