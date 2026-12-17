#include "pdf_reader.h"

#include <cstring>
#include <set>
#include <string_view>

#include "../leanify.h"

namespace pdf {

namespace {

// Bounds on what we are willing to follow: far beyond real files, small enough that hostile input can't loop.
constexpr size_t kMaxRevisions = 4096;
constexpr int kMaxLoadDepth = 4;
// "startxref" must be this close to the final "%%EOF".
constexpr size_t kStartxrefWindow = 1024;

bool SameEntry(uint64_t a_offset, uint32_t a_gen, uint64_t b_offset, uint32_t b_gen) {
  return a_offset == b_offset && a_gen == b_gen;
}

bool GetUIntValue(const Object* o, uint64_t* value) {
  return o && o->GetUInt(value);
}

}  // namespace

bool GetFilters(const Object& dict, std::vector<std::string>* filters, std::vector<Object>* parms) {
  filters->clear();
  parms->clear();
  const Object* f = dict.Find("Filter");
  if (f && f->type == Type::kName) {
    filters->push_back(f->text);
  } else if (f && f->type == Type::kArray) {
    for (const auto& item : f->array) {
      if (item.type != Type::kName)
        return false;
      filters->push_back(item.text);
    }
  } else if (f && f->type != Type::kNull) {
    return false;
  }
  const Object* p = dict.Find("DecodeParms");
  if (p && p->type == Type::kArray) {
    for (const auto& item : p->array) {
      if (item.type != Type::kDict && item.type != Type::kNull)
        return false;
      parms->push_back(item);
    }
  } else if (p && p->type == Type::kDict) {
    parms->push_back(*p);
  } else if (p && p->type != Type::kNull) {
    return false;
  }
  if (parms->size() > filters->size())
    return false;
  parms->resize(filters->size());
  return true;
}

bool Unpredict(const Object& parms, std::vector<uint8_t>* data) {
  if (parms.type == Type::kNull)
    return true;
  uint64_t predictor = 1, colors = 1, bpc = 8, columns = 1;
  if (const Object* o = parms.Find("Predictor"); o && !o->GetUInt(&predictor))
    return false;
  if (const Object* o = parms.Find("Colors"); o && !o->GetUInt(&colors))
    return false;
  if (const Object* o = parms.Find("BitsPerComponent"); o && !o->GetUInt(&bpc))
    return false;
  if (const Object* o = parms.Find("Columns"); o && !o->GetUInt(&columns))
    return false;
  if (predictor == 1)
    return true;
  if (colors == 0 || colors > 32 || columns == 0 || columns > (1u << 24) ||
      (bpc != 1 && bpc != 2 && bpc != 4 && bpc != 8 && bpc != 16))
    return false;
  std::vector<uint8_t>& d = *data;
  if (predictor == 2) {
    if (bpc != 8)
      return false;
    const size_t row = static_cast<size_t>(colors * columns);
    if (d.size() % row)
      return false;
    for (size_t start = 0; start < d.size(); start += row)
      for (size_t i = colors; i < row; i++)
        d[start + i] = static_cast<uint8_t>(d[start + i] + d[start + i - colors]);
    return true;
  }
  if (predictor < 10 || predictor > 15)
    return false;
  const size_t bpp = static_cast<size_t>((colors * bpc + 7) / 8);
  const size_t row = static_cast<size_t>((colors * bpc * columns + 7) / 8);
  if (d.size() % (row + 1))
    return false;
  std::vector<uint8_t> out(d.size() / (row + 1) * row);
  std::vector<uint8_t> prev(row, 0);
  for (size_t r = 0; r < d.size() / (row + 1); r++) {
    const uint8_t type = d[r * (row + 1)];
    const uint8_t* in = &d[r * (row + 1) + 1];
    uint8_t* cur = &out[r * row];
    for (size_t i = 0; i < row; i++) {
      const int a = i >= bpp ? cur[i - bpp] : 0;
      const int b = prev[i];
      const int c = i >= bpp ? prev[i - bpp] : 0;
      int pred;
      switch (type) {
        case 0: pred = 0; break;
        case 1: pred = a; break;
        case 2: pred = b; break;
        case 3: pred = (a + b) / 2; break;
        case 4: {
          const int p = a + b - c;
          const int pa = p > a ? p - a : a - p;
          const int pb = p > b ? p - b : b - p;
          const int pc = p > c ? p - c : c - p;
          pred = (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c);
          break;
        }
        default:
          return false;
      }
      cur[i] = static_cast<uint8_t>(in[i] + pred);
    }
    memcpy(prev.data(), cur, row);
  }
  d = std::move(out);
  return true;
}

bool DecodeStream(const Object& dict, const uint8_t* data, size_t size, std::vector<uint8_t>* out) {
  std::vector<std::string> filters;
  std::vector<Object> parms;
  if (!GetFilters(dict, &filters, &parms))
    return false;
  if (filters.empty()) {
    out->assign(data, data + size);
    return true;
  }
  if (filters.size() != 1 || filters[0] != "FlateDecode")
    return false;
  MallocBuffer inflated;
  if (!Inflate(data, size, /*zlib=*/true, &inflated))
    return false;
  out->assign(inflated.get(), inflated.get() + inflated.size);
  return Unpredict(parms[0], out);
}

bool DecodeAscii(const std::string& filter, const uint8_t* data, size_t size, std::vector<uint8_t>* out) {
  out->clear();
  size_t i = 0;
  if (filter == "ASCIIHexDecode") {
    int high = -1;
    for (; i < size; i++) {
      const uint8_t c = data[i];
      if (c == '>')
        break;
      if (IsWhitespace(c))
        continue;
      const int v = c >= '0' && c <= '9'   ? c - '0'
                    : c >= 'a' && c <= 'f' ? c - 'a' + 10
                    : c >= 'A' && c <= 'F' ? c - 'A' + 10
                                           : -1;
      if (v < 0)
        return false;
      if (high < 0) {
        high = v;
      } else {
        out->push_back(static_cast<uint8_t>((high << 4) | v));
        high = -1;
      }
    }
    if (i >= size)
      return false;
    i++;  // '>'
    if (high >= 0)
      out->push_back(static_cast<uint8_t>(high << 4));
  } else if (filter == "ASCII85Decode") {
    uint32_t group[5];
    int n = 0;
    for (; i < size; i++) {
      const uint8_t c = data[i];
      if (c == '~')
        break;
      if (IsWhitespace(c))
        continue;
      if (c == 'z' && n == 0) {
        out->insert(out->end(), 4, 0);
        continue;
      }
      if (c < '!' || c > 'u')
        return false;
      group[n++] = c - '!';
      if (n == 5) {
        uint64_t v = 0;
        for (int k = 0; k < 5; k++)
          v = v * 85 + group[k];
        if (v > UINT32_MAX)
          return false;
        for (int k = 3; k >= 0; k--)
          out->push_back(static_cast<uint8_t>(v >> (8 * k)));
        n = 0;
      }
    }
    if (i + 1 >= size || data[i + 1] != '>' || n == 1)
      return false;
    i += 2;  // "~>"
    if (n > 0) {
      // A final partial group of n characters holds n - 1 bytes; it is padded with 'u'.
      for (int k = n; k < 5; k++)
        group[k] = 84;
      uint64_t v = 0;
      for (int k = 0; k < 5; k++)
        v = v * 85 + group[k];
      if (v > UINT32_MAX)
        return false;
      for (int k = 0; k < n - 1; k++)
        out->push_back(static_cast<uint8_t>(v >> (8 * (3 - k))));
    }
  } else {
    return false;
  }
  for (; i < size; i++)
    if (!IsWhitespace(data[i]))
      return false;
  return true;
}

bool Reader::Fail(const std::string& reason) {
  if (error_.empty())
    error_ = reason;
  return false;
}

size_t Reader::InUseCount() const {
  size_t n = 0;
  for (const auto& [num, entry] : xref_)
    n += entry.kind != XrefEntry::kFree;
  return n;
}

bool DecodeLzw(const uint8_t* data, size_t size, bool early_change, size_t max_out, std::vector<uint8_t>* out) {
  // Table entries 258..4095 as (prefix code, last byte, length); 0..255 are single bytes, 256 clear, 257 end of data.
  struct Entry {
    uint16_t prefix;
    uint8_t last;
    uint32_t length;
  };
  std::vector<Entry> table(4096);
  for (int i = 0; i < 256; i++)
    table[i] = { 0, static_cast<uint8_t>(i), 1 };
  out->clear();
  uint32_t next = 258, width = 9;
  int prev = -1;
  size_t bit = 0;
  auto emit = [&](uint32_t code) {
    // Writes the string of |code| and returns its first byte.
    const size_t start = out->size();
    out->resize(start + table[code].length);
    for (size_t pos = out->size(); pos-- > start;) {
      (*out)[pos] = table[code].last;
      code = table[code].prefix;
    }
    return (*out)[start];
  };
  while (true) {
    if (bit > size * 8 || size * 8 - bit < width)
      return false;  // no end-of-data code
    uint32_t code = 0;
    for (uint32_t i = 0; i < width; i++, bit++)
      code = (code << 1) | ((data[bit / 8] >> (7 - bit % 8)) & 1);
    if (code == 256) {
      next = 258;
      width = 9;
      prev = -1;
      continue;
    }
    if (code == 257)
      return true;
    if (prev < 0) {
      if (code > 255)
        return false;
      emit(code);
    } else if (code < next) {
      if (table[code].length > max_out - std::min(max_out, out->size()))
        return false;
      const uint8_t first = emit(code);
      if (next < 4096)
        table[next++] = { static_cast<uint16_t>(prev), first, table[prev].length + 1 };
    } else if (code == next && next < 4096) {
      if (table[prev].length + 1 > max_out - std::min(max_out, out->size()))
        return false;
      // The new entry is prev's string plus prev's first byte.
      const uint8_t first = emit(static_cast<uint32_t>(prev));
      out->push_back(first);
      table[next++] = { static_cast<uint16_t>(prev), first, table[prev].length + 1 };
    } else {
      return false;
    }
    if (out->size() > max_out)
      return false;
    prev = static_cast<int>(code);
    if (width < 12 && next + (early_change ? 1 : 0) >= (1u << width))
      width++;
  }
}

bool Reader::Location(uint32_t num, uint64_t* offset, uint32_t* stream) const {
  auto it = xref_.find(num);
  if (it == xref_.end() || it->second.kind == XrefEntry::kFree)
    return false;
  *offset = it->second.kind == XrefEntry::kOffset ? it->second.offset : 0;
  *stream = it->second.kind == XrefEntry::kCompressed ? static_cast<uint32_t>(it->second.offset) : 0;
  return true;
}

bool Reader::Open() {
  // Header: "%PDF-" digits "." digits, at offset 0.
  if (size_ < 8 || memcmp(data_, "%PDF-", 5) != 0)
    return Fail("no header");
  size_t p = 5;
  while (p < size_ && data_[p] >= '0' && data_[p] <= '9')
    p++;
  if (p == 5 || p >= size_ || data_[p] != '.')
    return Fail("bad header version");
  size_t minor = ++p;
  while (p < size_ && data_[p] >= '0' && data_[p] <= '9')
    p++;
  if (p == minor || p - 5 > 8)
    return Fail("bad header version");
  version_.assign(reinterpret_cast<const char*>(data_) + 5, p - 5);

  // The file must end with "%%EOF" (whitespace after it is fine). Anything else after it could be a second file
  // glued on, which a rewrite would drop.
  size_t end = size_;
  while (end > 0 && IsWhitespace(data_[end - 1]))
    end--;
  if (end < 5 || memcmp(data_ + end - 5, "%%EOF", 5) != 0)
    return Fail("data after %%EOF, or no %%EOF");
  const size_t eof = end - 5;
  const std::string_view file(reinterpret_cast<const char*>(data_), eof);
  const size_t window_start = eof > kStartxrefWindow ? eof - kStartxrefWindow : 0;
  const size_t sx = file.rfind("startxref");
  if (sx == std::string_view::npos || sx < window_start)
    return Fail("no startxref");
  Lexer lx(data_, eof, sx + 9);
  uint64_t offset = 0;
  if (!lx.ReadUInt(&offset))
    return Fail("bad startxref");
  lx.SkipWhitespace();
  if (!lx.AtEnd())
    return Fail("unexpected data before %%EOF");

  // Cross-reference sections, newest first. The first entry seen for an object number wins.
  std::set<uint64_t> visited;
  std::vector<Object> older_trailers;
  bool first = true;
  while (true) {
    if (offset >= size_ || !visited.insert(offset).second || visited.size() > kMaxRevisions)
      return Fail("bad /Prev chain");
    XrefSection section;
    Object trailer;
    bool from_stream = false;
    Lexer x(data_, size_, offset);
    x.SkipWhitespace();
    if (x.PeekKeyword("xref")) {
      if (!ReadClassicSection(x.pos(), &section, &trailer))
        return false;
      if (const Object* stm = trailer.Find("XRefStm")) {
        // Hybrid file: the xref stream adds the entries a pre-1.5 reader doesn't see. An in-use entry wins over a
        // free one; two different in-use entries for one object in one revision are ambiguous.
        uint64_t stm_offset = 0;
        if (!stm->GetUInt(&stm_offset) || stm_offset >= size_)
          return Fail("bad /XRefStm");
        XrefSection stm_section;
        Object stm_dict;
        if (!ReadXrefStream(stm_offset, &stm_section, &stm_dict))
          return false;
        for (const auto& [num, entry] : stm_section) {
          auto it = section.find(num);
          if (it == section.end() || it->second.kind == XrefEntry::kFree) {
            section[num] = entry;
          } else if (entry.kind != XrefEntry::kFree &&
                     (entry.kind != it->second.kind ||
                      !SameEntry(entry.offset, entry.gen, it->second.offset, it->second.gen))) {
            return Fail("hybrid xref conflict");
          }
        }
      }
    } else {
      if (!ReadXrefStream(x.pos(), &section, &trailer))
        return false;
      from_stream = true;
    }
    for (const auto& [num, entry] : section)
      xref_.emplace(num, entry);
    if (trailer.Find("Encrypt"))
      return Fail("encrypted");
    uint64_t prev = 0;
    const Object* prev_obj = trailer.Find("Prev");
    if (prev_obj && !prev_obj->GetUInt(&prev))
      return Fail("bad /Prev");
    if (first) {
      trailer_ = trailer;
      for (const char* key : { "Size", "Prev", "XRefStm" })
        trailer_.Erase(key);
      if (from_stream) {
        for (const char* key : { "Type", "W", "Index", "Filter", "DecodeParms", "Length", "F", "FFilter",
                                 "FDecodeParms", "DL" })
          trailer_.Erase(key);
      }
      first = false;
    } else {
      older_trailers.push_back(std::move(trailer));
    }
    if (!prev_obj)
      break;
    offset = prev;
  }

  const Object* root = trailer_.Find("Root");
  if (!root || root->type != Type::kRef)
    return Fail("no /Root");
  // An update's trailer repeats every entry of the previous one; if it doesn't, readers disagree on what applies.
  for (const auto& older : older_trailers)
    for (const char* key : { "Root", "Info", "ID" })
      if (older.Find(key) && !trailer_.Find(key))
        return Fail("trailer entries missing in an update");
  if (InUseCount() == 0)
    return Fail("no objects");
  // /Size is not checked against the entries: some writers get it wrong by one, and readers look objects up in the
  // cross-reference data, not by /Size. The output gets a correct /Size.

  // Linearized: the first object in the file has /Linearized.
  Lexer l(data_, size_, 0);
  l.SkipWhitespaceAndComments();
  uint64_t num = 0, gen = 0;
  Object first_obj;
  if (l.ReadUInt(&num) && l.ReadUInt(&gen) && l.ReadKeyword("obj") && l.ReadObject(&first_obj) &&
      first_obj.Find("Linearized"))
    linearized_ = true;
  return true;
}

bool Reader::ReadClassicSection(size_t offset, XrefSection* section, Object* trailer) {
  Lexer lx(data_, size_, offset);
  if (!lx.ReadKeyword("xref"))
    return Fail("bad xref table");
  while (!lx.PeekKeyword("trailer")) {
    uint64_t start = 0, count = 0;
    if (!lx.ReadUInt(&start) || !lx.ReadUInt(&count))
      return Fail("bad xref subsection");
    // Every entry takes at least 18 bytes, which bounds the loop.
    if (count > (size_ - lx.pos()) / 18 || start > UINT32_MAX - count)
      return Fail("bad xref subsection");
    for (uint64_t i = 0; i < count; i++) {
      uint64_t off = 0, gen = 0;
      if (!lx.ReadUInt(&off) || !lx.ReadUInt(&gen) || gen > UINT16_MAX)
        return Fail("bad xref entry");
      XrefEntry entry;
      if (lx.ReadKeyword("n")) {
        entry.kind = XrefEntry::kOffset;
      } else if (lx.ReadKeyword("f")) {
        entry.kind = XrefEntry::kFree;
      } else {
        return Fail("bad xref entry");
      }
      entry.offset = off;
      entry.gen = static_cast<uint32_t>(gen);
      if (!section->emplace(static_cast<uint32_t>(start + i), entry).second)
        return Fail("duplicate xref entry");
    }
  }
  lx.ReadKeyword("trailer");
  if (!lx.ReadObject(trailer) || trailer->type != Type::kDict)
    return Fail("bad trailer");
  return true;
}

bool Reader::ReadXrefStream(size_t offset, XrefSection* section, Object* dict) {
  Lexer lx(data_, size_, offset);
  uint64_t num = 0, gen = 0;
  if (!lx.ReadUInt(&num) || !lx.ReadUInt(&gen) || num > UINT32_MAX || gen > UINT16_MAX)
    return Fail("bad xref offset");
  LoadedObject obj;
  if (!ParseIndirect(offset, static_cast<uint32_t>(num), static_cast<uint16_t>(gen), false, &obj))
    return false;
  if (!obj.is_stream || !obj.value.Find("Type") || !obj.value.Find("Type")->IsName("XRef"))
    return Fail("bad xref stream");
  std::vector<uint8_t> rows;
  if (!DecodeStream(obj.value, obj.data, obj.size, &rows))
    return Fail("cannot decode xref stream");

  const Object* w = obj.value.Find("W");
  uint64_t widths[3];
  if (!w || w->type != Type::kArray || w->array.size() != 3)
    return Fail("bad xref stream /W");
  size_t row_size = 0;
  for (int i = 0; i < 3; i++) {
    if (!w->array[i].GetUInt(&widths[i]) || widths[i] > 8)
      return Fail("bad xref stream /W");
    row_size += static_cast<size_t>(widths[i]);
  }
  if (row_size == 0)
    return Fail("bad xref stream /W");
  uint64_t size = 0;
  if (!GetUIntValue(obj.value.Find("Size"), &size))
    return Fail("bad xref stream /Size");
  std::vector<uint64_t> index;
  if (const Object* idx = obj.value.Find("Index")) {
    if (idx->type != Type::kArray || idx->array.size() % 2)
      return Fail("bad xref stream /Index");
    for (const auto& item : idx->array) {
      uint64_t v = 0;
      if (!item.GetUInt(&v))
        return Fail("bad xref stream /Index");
      index.push_back(v);
    }
  } else {
    index = { 0, size };
  }

  size_t pos = 0;
  for (size_t s = 0; s < index.size(); s += 2) {
    const uint64_t start = index[s], count = index[s + 1];
    if (count > (rows.size() - pos) / row_size || start > UINT32_MAX - count)
      return Fail("xref stream too short");
    for (uint64_t i = 0; i < count; i++) {
      uint64_t field[3];
      for (int f = 0; f < 3; f++) {
        field[f] = 0;
        for (uint64_t b = 0; b < widths[f]; b++)
          field[f] = (field[f] << 8) | rows[pos++];
      }
      if (widths[0] == 0)
        field[0] = 1;
      XrefEntry entry;
      switch (field[0]) {
        case 0:
          entry.kind = XrefEntry::kFree;
          break;
        case 1:
          if (field[2] > UINT16_MAX)
            return Fail("bad xref stream entry");
          entry.kind = XrefEntry::kOffset;
          break;
        case 2:
          if (field[1] > UINT32_MAX || field[2] > UINT32_MAX)
            return Fail("bad xref stream entry");
          entry.kind = XrefEntry::kCompressed;
          break;
        default:
          return Fail("unknown xref stream entry type");
      }
      entry.offset = field[1];
      entry.gen = static_cast<uint32_t>(field[2]);
      if (!section->emplace(static_cast<uint32_t>(start + i), entry).second)
        return Fail("duplicate xref entry");
    }
  }
  *dict = std::move(obj.value);
  return true;
}

bool Reader::ParseIndirect(size_t offset, uint32_t num, uint16_t gen, bool resolve_length, LoadedObject* out) {
  if (offset >= size_)
    return Fail("object offset out of range");
  Lexer lx(data_, size_, offset);
  // Only whitespace may come before the object (some writers' offsets point at the preceding EOL).
  lx.SkipWhitespace();
  uint64_t n = 0, g = 0;
  if (!lx.ReadUInt(&n) || !lx.ReadUInt(&g) || n != num || g != gen || !lx.ReadKeyword("obj"))
    return Fail("xref offset doesn't point at the object");
  *out = LoadedObject();
  if (!lx.ReadObject(&out->value))
    return Fail("cannot parse object");
  if (out->value.type == Type::kDict && lx.ReadKeyword("stream")) {
    size_t pos = lx.pos();
    if (pos + 1 < size_ && data_[pos] == '\r' && data_[pos + 1] == '\n') {
      pos += 2;
    } else if (pos < size_ && data_[pos] == '\n') {
      pos++;
    } else {
      return Fail("bad EOL after 'stream'");
    }
    const Object* len = out->value.Find("Length");
    uint64_t length = 0;
    if (!len) {
      return Fail("stream without /Length");
    } else if (len->type == Type::kRef && resolve_length) {
      LoadedObject len_obj;
      bool found = false;
      if (!Load(len->num, len->gen, &len_obj, &found))
        return false;
      if (!found || len_obj.is_stream || !len_obj.value.GetUInt(&length))
        return Fail("bad indirect /Length");
    } else if (!len->GetUInt(&length)) {
      return Fail("bad /Length");
    }
    if (length > size_ - pos)
      return Fail("stream runs past the end of the file");
    out->is_stream = true;
    out->data = data_ + pos;
    out->size = static_cast<size_t>(length);
    out->value.Set("Length", Object::Number(length));
    lx.set_pos(pos + static_cast<size_t>(length));
    // Only whitespace may follow the data: anything else (even a comment) means /Length is wrong, and readers that
    // search for "endstream" would see other data than readers that trust /Length.
    lx.SkipWhitespace();
    if (lx.AtEnd() || data_[lx.pos()] == '%' || !lx.ReadKeyword("endstream"))
      return Fail("/Length doesn't end at 'endstream'");
  }
  if (!lx.ReadKeyword("endobj"))
    return Fail("no 'endobj'");
  lx.SkipWhitespace();
  out->end = lx.pos();
  return true;
}

bool Reader::Load(uint32_t num, uint16_t gen, LoadedObject* out, bool* found) {
  *found = false;
  // Object 0 is always the head of the free list.
  if (num == 0)
    return true;
  auto it = xref_.find(num);
  if (it == xref_.end() || it->second.kind == XrefEntry::kFree)
    return true;
  const XrefEntry entry = it->second;
  if (entry.kind == XrefEntry::kOffset) {
    if (entry.gen != gen)
      return true;
    if (load_depth_ >= kMaxLoadDepth)
      return Fail("references nested too deep");
    load_depth_++;
    bool ok = ParseIndirect(static_cast<size_t>(entry.offset), num, gen, true, out);
    load_depth_--;
    if (!ok)
      return false;
    *found = true;
    return true;
  }
  // In an object stream: generation 0.
  if (gen != 0)
    return true;
  const ObjectStream* stream = nullptr;
  if (load_depth_ >= kMaxLoadDepth)
    return Fail("references nested too deep");
  load_depth_++;
  bool ok = LoadObjectStream(static_cast<uint32_t>(entry.offset), &stream);
  load_depth_--;
  if (!ok)
    return false;
  if (entry.gen >= stream->objects.size() || stream->objects[entry.gen].first != num)
    return Fail("object not in its object stream");
  *out = LoadedObject();
  out->value = stream->objects[entry.gen].second;
  *found = true;
  return true;
}

bool Reader::LoadObjectStream(uint32_t num, const ObjectStream** out) {
  if (auto cached = object_streams_.find(num); cached != object_streams_.end()) {
    *out = &cached->second;
    return true;
  }
  auto it = xref_.find(num);
  if (it == xref_.end() || it->second.kind != XrefEntry::kOffset)
    return Fail("object stream not found");
  LoadedObject obj;
  if (!ParseIndirect(static_cast<size_t>(it->second.offset), num, static_cast<uint16_t>(it->second.gen), true, &obj))
    return false;
  if (!obj.is_stream || !obj.value.Find("Type") || !obj.value.Find("Type")->IsName("ObjStm"))
    return Fail("bad object stream");
  uint64_t n = 0, first = 0;
  if (!GetUIntValue(obj.value.Find("N"), &n) || !GetUIntValue(obj.value.Find("First"), &first))
    return Fail("bad object stream");
  std::vector<uint8_t> decoded;
  if (!DecodeStream(obj.value, obj.data, obj.size, &decoded))
    return Fail("cannot decode object stream");
  if (first > decoded.size() || n > decoded.size() / 4 + 1)
    return Fail("bad object stream");

  ObjectStream result;
  const size_t first_pos = static_cast<size_t>(first);
  Lexer header(decoded.data(), first_pos);
  std::vector<std::pair<uint64_t, uint64_t>> pairs;
  for (uint64_t i = 0; i < n; i++) {
    uint64_t obj_num = 0, offset = 0;
    if (!header.ReadUInt(&obj_num) || !header.ReadUInt(&offset) || obj_num > UINT32_MAX ||
        offset >= decoded.size() - first_pos)
      return Fail("bad object stream header");
    pairs.emplace_back(obj_num, offset);
  }
  for (const auto& [obj_num, offset] : pairs) {
    Lexer body(decoded.data(), decoded.size(), first_pos + static_cast<size_t>(offset));
    Object value;
    if (!body.ReadObject(&value))
      return Fail("cannot parse object in object stream");
    result.objects.emplace_back(static_cast<uint32_t>(obj_num), std::move(value));
  }
  auto [pos, inserted] = object_streams_.emplace(num, std::move(result));
  *out = &pos->second;
  return true;
}

}  // namespace pdf
