#include "icns.h"

#include <cstring>
#include <string>
#include <vector>

#include "../bytes.h"
#include "../leanify.h"
#include "../log.h"
#include "png.h"

const uint8_t Icns::header_magic[] = { 'i', 'c', 'n', 's' };

namespace {

constexpr size_t kHeaderSize = 8;  // type or magic + big-endian length

struct Element {
  uint32_t offset;  // in the input, of the element header
  uint32_t length;  // including the header
};

bool HasType(const uint8_t* p, const char* type) {
  return memcmp(p, type, 4) == 0;
}

}  // namespace

size_t Icns::Leanify(size_t size_leanified /*= 0*/) {
  // Validate the whole structure before writing anything.
  if (size_ < kHeaderSize || ReadBE32(fp_ + 4) != size_) {
    VerbosePrint("ICNS length does not match the file, skip.");
    return Format::Leanify(size_leanified);
  }

  std::vector<Element> elements;
  int toc_index = -1;
  for (size_t pos = kHeaderSize; pos < size_;) {
    if (size_ - pos < kHeaderSize) {
      VerbosePrint("ICNS element header truncated, skip.");
      return Format::Leanify(size_leanified);
    }
    const uint32_t length = ReadBE32(fp_ + pos + 4);
    if (length < kHeaderSize || length > size_ - pos) {
      VerbosePrint("ICNS element length out of range, skip.");
      return Format::Leanify(size_leanified);
    }
    if (HasType(fp_ + pos, "TOC ")) {
      if (toc_index >= 0) {
        VerbosePrint("ICNS has more than one TOC, skip.");
        return Format::Leanify(size_leanified);
      }
      toc_index = static_cast<int>(elements.size());
    }
    elements.push_back({ static_cast<uint32_t>(pos), length });
    pos += length;
  }

  // The TOC lists (type, length) of every other element, in file order.
  if (toc_index >= 0) {
    const Element& toc = elements[toc_index];
    const uint8_t* entry = fp_ + toc.offset + kHeaderSize;
    size_t listed = 0;
    if ((toc.length - kHeaderSize) % 8 != 0 || (toc.length - kHeaderSize) / 8 != elements.size() - 1) {
      VerbosePrint("ICNS TOC does not list every element, skip.");
      return Format::Leanify(size_leanified);
    }
    for (size_t i = 0; i < elements.size(); i++) {
      if (static_cast<int>(i) == toc_index)
        continue;
      const uint8_t* e = entry + listed * 8;
      if (memcmp(e, fp_ + elements[i].offset, 4) != 0 || ReadBE32(e + 4) != elements[i].length) {
        VerbosePrint("ICNS TOC does not match the elements, skip.");
        return Format::Leanify(size_leanified);
      }
      listed++;
    }
  }

  // Rewrite: each element is moved to the write position and its data leanified there. Elements are read before
  // anything at or after their position is written.
  uint8_t* const out = fp_ - size_leanified;
  std::vector<uint32_t> new_lengths(elements.size());
  size_t write_pos = kHeaderSize;
  for (size_t i = 0; i < elements.size(); i++) {
    const Element& e = elements[i];
    uint8_t type[4];
    memcpy(type, fp_ + e.offset, 4);
    uint8_t* data = fp_ + e.offset + kHeaderSize;
    const size_t data_length = e.length - kHeaderSize;
    // Bytes between where the data is and where it goes.
    const size_t shift = size_leanified + e.offset - write_pos;

    size_t new_data_length = data_length;
    const bool is_png = data_length >= sizeof(Png::header_magic) &&
                        memcmp(data, Png::header_magic, sizeof(Png::header_magic)) == 0;
    const bool is_icns = data_length >= sizeof(header_magic) && memcmp(data, header_magic, sizeof(header_magic)) == 0;
    if ((is_png || is_icns) && CanRecurse()) {
      VerbosePrint("-> ", std::string(reinterpret_cast<const char*>(type), 4));
      new_data_length = LeanifyFile(data, data_length, shift, "", depth_ + 1);
    } else {
      memmove(data - shift, data, data_length);
    }

    memcpy(out + write_pos, type, 4);
    new_lengths[i] = static_cast<uint32_t>(new_data_length + kHeaderSize);
    WriteBE32(out + write_pos + 4, new_lengths[i]);
    write_pos += new_lengths[i];
  }

  // Update the TOC (its own length is unchanged, so its position is the same as computed above).
  if (toc_index >= 0) {
    size_t toc_pos = kHeaderSize;
    for (int i = 0; i < toc_index; i++)
      toc_pos += new_lengths[i];
    uint8_t* entry = out + toc_pos + kHeaderSize;
    for (size_t i = 0; i < elements.size(); i++) {
      if (static_cast<int>(i) == toc_index)
        continue;
      WriteBE32(entry + 4, new_lengths[i]);
      entry += 8;
    }
  }

  memcpy(out, header_magic, sizeof(header_magic));
  WriteBE32(out + 4, static_cast<uint32_t>(write_pos));
  return write_pos;
}
