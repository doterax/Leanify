#include "pdf_writer.h"

#include <algorithm>
#include <map>

namespace pdf {

namespace {

std::string Padded(uint64_t value, size_t width) {
  std::string s = std::to_string(value);
  return s.size() < width ? std::string(width - s.size(), '0') + s : s;
}

// Bytes needed to store |value| big-endian (at least 1).
size_t ByteWidth(uint64_t value) {
  size_t w = 1;
  while (w < 8 && (value >> (8 * w)) != 0)
    w++;
  return w;
}

}  // namespace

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

std::string FileHeader(const std::string& version) {
  return "%PDF-" + version + "\n%\xE2\xE3\xCF\xD3\n";
}

std::string XrefStreamObject(uint32_t num, const std::map<uint32_t, XrefRow>& rows, uint64_t size, const Object& extra,
                             ZlibCompressor compress) {
  uint64_t max2 = 0, max3 = 0;
  for (const auto& [n, e] : rows) {
    if (n == 0)
      continue;
    max2 = std::max(max2, e.field2);
    max3 = std::max(max3, e.field3);
  }
  const size_t w2 = ByteWidth(max2), w3 = ByteWidth(max3);
  const size_t row = 1 + w2 + w3;
  // Object 0 heads the free list; its "next generation" is the largest value the field holds.
  const uint64_t free_gen = w3 >= 8 ? UINT64_MAX : (uint64_t{ 1 } << (8 * w3)) - 1;

  Object index;
  index.type = Type::kArray;
  std::vector<uint8_t> data_rows;
  uint32_t run_start = 0, run_count = 0;
  for (const auto& [n, e] : rows) {
    if (run_count != 0 && n != run_start + run_count) {
      index.array.push_back(Object::Number(run_start));
      index.array.push_back(Object::Number(run_count));
      run_count = 0;
    }
    if (run_count == 0)
      run_start = n;
    run_count++;
    const XrefRow r = n == 0 ? XrefRow{ 0, 0, free_gen } : e;
    data_rows.push_back(r.type);
    for (size_t b = w2; b-- > 0;)
      data_rows.push_back(static_cast<uint8_t>(r.field2 >> (8 * b)));
    for (size_t b = w3; b-- > 0;)
      data_rows.push_back(static_cast<uint8_t>(r.field3 >> (8 * b)));
  }
  if (run_count != 0) {
    index.array.push_back(Object::Number(run_start));
    index.array.push_back(Object::Number(run_count));
  }
  // PNG "Up" prediction usually helps the offsets; keep whichever is smaller.
  std::vector<uint8_t> predicted;
  for (size_t r = 0; r < data_rows.size() / row; r++) {
    predicted.push_back(2);
    for (size_t i = 0; i < row; i++)
      predicted.push_back(static_cast<uint8_t>(data_rows[r * row + i] - (r ? data_rows[(r - 1) * row + i] : 0)));
  }
  std::vector<uint8_t> plain_z = compress(data_rows.data(), data_rows.size());
  std::vector<uint8_t> predicted_z = compress(predicted.data(), predicted.size());
  const bool use_predictor = predicted_z.size() + 40 < plain_z.size();  // "/DecodeParms<<...>>" costs ~40 bytes
  const std::vector<uint8_t>& data = use_predictor ? predicted_z : plain_z;

  Object dict;
  dict.type = Type::kDict;
  dict.Set("Type", Object::Name("XRef"));
  dict.Set("Size", Object::Number(size));
  if (!(index.array.size() == 2 && index.array[0].text == "0"))
    dict.Set("Index", index);
  Object w;
  w.type = Type::kArray;
  w.array = { Object::Number(1), Object::Number(w2), Object::Number(w3) };
  dict.Set("W", w);
  for (const auto& entry : extra.dict)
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
  std::string out;
  WriteIndirect(num, 0, dict, true, data.data(), data.size(), &out);
  return out;
}

std::vector<size_t> LayoutByNumber(const std::vector<OutObject>& objects) {
  std::vector<size_t> order(objects.size());
  for (size_t i = 0; i < order.size(); i++)
    order[i] = i;
  std::sort(order.begin(), order.end(), [&](size_t a, size_t b) { return objects[a].num < objects[b].num; });
  return order;
}

std::string Write(const std::string& version, const std::vector<OutObject>& objects, const std::vector<size_t>& layout,
                  const Object& trailer) {
  std::string out = FileHeader(version);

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
  std::map<uint32_t, XrefRow> entries;
  std::string out = FileHeader(version);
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
    std::vector<std::pair<uint32_t, const Object*>> members;
    for (size_t i = start; i < end; i++) {
      members.emplace_back(packed[i]->num, &packed[i]->value);
      entries[packed[i]->num] = { 2, stream_num, i - start };
    }
    entries[stream_num] = { 1, out.size(), 0 };
    out += ObjectStreamObject(stream_num, members, options.compress);
    ++*added;
  }

  // The xref stream lists itself too.
  const uint32_t xref_num = next_num++;
  const size_t xref_offset = out.size();
  entries[xref_num] = { 1, xref_offset, 0 };
  entries[0] = {};
  ++*added;
  out += XrefStreamObject(xref_num, entries, static_cast<uint64_t>(entries.rbegin()->first) + 1, trailer,
                          options.compress);
  out += "startxref\n" + std::to_string(xref_offset) + "\n%%EOF\n";
  return out;
}

std::string ObjectStreamObject(uint32_t num, const std::vector<std::pair<uint32_t, const Object*>>& members,
                               ZlibCompressor compress) {
  std::string header, body;
  for (const auto& [member_num, value] : members) {
    header += std::to_string(member_num) + ' ' + std::to_string(body.size()) + ' ';
    Serialize(*value, &body);
    body += '\n';
  }
  const std::string content = header + body;
  std::vector<uint8_t> z = compress(reinterpret_cast<const uint8_t*>(content.data()), content.size());
  Object dict;
  dict.type = Type::kDict;
  dict.Set("Type", Object::Name("ObjStm"));
  dict.Set("N", Object::Number(members.size()));
  dict.Set("First", Object::Number(header.size()));
  dict.Set("Filter", Object::Name("FlateDecode"));
  dict.Set("Length", Object::Number(z.size()));
  std::string out;
  WriteIndirect(num, 0, dict, true, z.data(), z.size(), &out);
  return out;
}

}  // namespace pdf
