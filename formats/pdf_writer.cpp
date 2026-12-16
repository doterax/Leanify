#include "pdf_writer.h"

#include <algorithm>
#include <map>

namespace pdf {

namespace {

std::string Padded(uint64_t value, size_t width) {
  std::string s = std::to_string(value);
  return s.size() < width ? std::string(width - s.size(), '0') + s : s;
}

void WriteIndirect(uint32_t num, uint16_t gen, const Object& value, bool is_stream, const uint8_t* data, size_t size,
                   std::string* out) {
  *out += std::to_string(num);
  *out += ' ';
  *out += std::to_string(gen);
  *out += " obj\n";
  Serialize(value, out);
  if (is_stream) {
    *out += "\nstream\n";
    out->append(reinterpret_cast<const char*>(data), size);
    *out += "\nendstream";
  }
  *out += "\nendobj\n";
}

std::string Header(const std::string& version) {
  return "%PDF-" + version + "\n%\xE2\xE3\xCF\xD3\n";
}

// Bytes needed to store |value| big-endian (at least 1).
size_t ByteWidth(uint64_t value) {
  size_t w = 1;
  while (w < 8 && (value >> (8 * w)) != 0)
    w++;
  return w;
}

}  // namespace

std::vector<size_t> LayoutByNumber(const std::vector<OutObject>& objects) {
  std::vector<size_t> order(objects.size());
  for (size_t i = 0; i < order.size(); i++)
    order[i] = i;
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return objects[a].num < objects[b].num; });
  return order;
}

std::string Write(const std::string& version, const std::vector<OutObject>& objects, const std::vector<size_t>& layout,
                  const Object& trailer) {
  std::string out = Header(version);

  // Object number -> (offset, generation).
  std::map<uint32_t, std::pair<size_t, uint16_t>> offsets;
  for (size_t index : layout) {
    const OutObject& obj = objects[index];
    offsets[obj.num] = { out.size(), obj.gen };
    WriteIndirect(obj.num, obj.gen, obj.value, obj.is_stream, obj.data, obj.size, &out);
  }

  // Classic xref: one subsection per run of consecutive numbers, object 0 as the head of the free list.
  const size_t xref_offset = out.size();
  out += "xref\n";
  std::vector<uint32_t> nums = { 0 };
  for (const auto& [num, entry] : offsets)
    nums.push_back(num);
  for (size_t start = 0; start < nums.size();) {
    size_t end = start + 1;
    while (end < nums.size() && nums[end] == nums[end - 1] + 1)
      end++;
    out += std::to_string(nums[start]) + ' ' + std::to_string(end - start) + '\n';
    for (size_t i = start; i < end; i++) {
      if (nums[i] == 0) {
        out += "0000000000 65535 f \n";
      } else {
        const auto& [offset, gen] = offsets[nums[i]];
        out += Padded(offset, 10) + ' ' + Padded(gen, 5) + " n \n";
      }
    }
    start = end;
  }

  Object t;
  t.type = Type::kDict;
  t.Set("Size", Object::Number(static_cast<uint64_t>(nums.back()) + 1));
  for (const auto& entry : trailer.dict)
    if (entry.key != "Size")
      t.Set(entry.key, entry.value);
  out += "trailer\n";
  Serialize(t, &out);
  out += "\nstartxref\n" + std::to_string(xref_offset) + "\n%%EOF\n";
  return out;
}

std::string WriteCompact(const std::string& version, const std::vector<OutObject>& objects,
                         const std::vector<size_t>& layout, const Object& trailer, const CompactOptions& options,
                         size_t* added) {
  struct Entry {
    uint8_t type;  // 1: at an offset, 2: in an object stream
    uint64_t field2;
    uint64_t field3;
  };
  std::map<uint32_t, Entry> entries;
  std::string out = Header(version);
  uint32_t next_num = options.first_new_num;
  *added = 0;

  // Streams and objects with generation != 0 can't be in an object stream; they are written first, in layout order.
  std::vector<const OutObject*> packed;
  for (size_t index : layout) {
    const OutObject& obj = objects[index];
    if (obj.is_stream || obj.gen != 0) {
      entries[obj.num] = { 1, out.size(), obj.gen };
      WriteIndirect(obj.num, obj.gen, obj.value, obj.is_stream, obj.data, obj.size, &out);
    } else {
      packed.push_back(&obj);
    }
  }

  // Object streams: "num offset" pairs, then the objects, one per line.
  for (size_t start = 0; start < packed.size(); start += options.objects_per_stream) {
    const size_t end = std::min(packed.size(), start + options.objects_per_stream);
    const uint32_t stream_num = next_num++;
    std::string header, body;
    for (size_t i = start; i < end; i++) {
      header += std::to_string(packed[i]->num) + ' ' + std::to_string(body.size()) + ' ';
      Serialize(packed[i]->value, &body);
      body += '\n';
      entries[packed[i]->num] = { 2, stream_num, i - start };
    }
    const std::string content = header + body;
    std::vector<uint8_t> z =
        options.compress(reinterpret_cast<const uint8_t*>(content.data()), content.size());
    Object dict;
    dict.type = Type::kDict;
    dict.Set("Type", Object::Name("ObjStm"));
    dict.Set("N", Object::Number(end - start));
    dict.Set("First", Object::Number(header.size()));
    dict.Set("Filter", Object::Name("FlateDecode"));
    dict.Set("Length", Object::Number(z.size()));
    entries[stream_num] = { 1, out.size(), 0 };
    WriteIndirect(stream_num, 0, dict, true, z.data(), z.size(), &out);
    ++*added;
  }

  // The xref stream lists itself too.
  const uint32_t xref_num = next_num++;
  const size_t xref_offset = out.size();
  entries[xref_num] = { 1, xref_offset, 0 };
  ++*added;
  uint64_t max2 = 0, max3 = 0;
  for (const auto& [num, e] : entries) {
    max2 = std::max(max2, e.field2);
    max3 = std::max(max3, e.field3);
  }
  const size_t w2 = ByteWidth(max2), w3 = ByteWidth(max3);
  const size_t row = 1 + w2 + w3;
  // Object 0 heads the free list; its "next generation" is the largest value the field holds.
  const uint64_t free_gen = w3 >= 8 ? UINT64_MAX : (uint64_t{ 1 } << (8 * w3)) - 1;

  std::vector<uint32_t> nums = { 0 };
  for (const auto& [num, e] : entries)
    nums.push_back(num);
  std::vector<uint8_t> rows;
  Object index;
  index.type = Type::kArray;
  for (size_t start = 0; start < nums.size();) {
    size_t end = start + 1;
    while (end < nums.size() && nums[end] == nums[end - 1] + 1)
      end++;
    index.array.push_back(Object::Number(nums[start]));
    index.array.push_back(Object::Number(end - start));
    start = end;
  }
  for (uint32_t num : nums) {
    Entry e = num == 0 ? Entry{ 0, 0, free_gen } : entries[num];
    rows.push_back(e.type);
    for (size_t b = w2; b-- > 0;)
      rows.push_back(static_cast<uint8_t>(e.field2 >> (8 * b)));
    for (size_t b = w3; b-- > 0;)
      rows.push_back(static_cast<uint8_t>(e.field3 >> (8 * b)));
  }
  // PNG "Up" prediction usually helps the offsets; keep whichever is smaller.
  std::vector<uint8_t> predicted;
  for (size_t r = 0; r < rows.size() / row; r++) {
    predicted.push_back(2);
    for (size_t i = 0; i < row; i++)
      predicted.push_back(static_cast<uint8_t>(rows[r * row + i] - (r ? rows[(r - 1) * row + i] : 0)));
  }
  std::vector<uint8_t> plain_z = options.compress(rows.data(), rows.size());
  std::vector<uint8_t> predicted_z = options.compress(predicted.data(), predicted.size());
  const bool use_predictor = predicted_z.size() + 40 < plain_z.size();  // "/DecodeParms<<...>>" costs ~40 bytes
  const std::vector<uint8_t>& data = use_predictor ? predicted_z : plain_z;

  Object dict;
  dict.type = Type::kDict;
  dict.Set("Type", Object::Name("XRef"));
  dict.Set("Size", Object::Number(static_cast<uint64_t>(nums.back()) + 1));
  if (!(index.array.size() == 2 && index.array[0].text == "0"))
    dict.Set("Index", index);
  Object w;
  w.type = Type::kArray;
  w.array = { Object::Number(1), Object::Number(w2), Object::Number(w3) };
  dict.Set("W", w);
  for (const auto& entry : trailer.dict)
    if (!dict.Find(entry.key))
      dict.Set(entry.key, entry.value);
  dict.Set("Filter", Object::Name("FlateDecode"));
  if (use_predictor) {
    Object parms;
    parms.type = Type::kDict;
    parms.Set("Predictor", Object::Number(12));
    parms.Set("Columns", Object::Number(row));
    dict.Set("DecodeParms", parms);
  }
  dict.Set("Length", Object::Number(data.size()));
  WriteIndirect(xref_num, 0, dict, true, data.data(), data.size(), &out);
  out += "startxref\n" + std::to_string(xref_offset) + "\n%%EOF\n";
  return out;
}

}  // namespace pdf
