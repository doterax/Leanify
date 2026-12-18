#include "tar.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "../log.h"
#include "../leanify.h"
#include "../utils.h"
#include "../options.h"

using std::string;

namespace {

constexpr size_t kBlockSize = 512;
constexpr size_t kTrailerSize = 2 * kBlockSize;

int CalcChecksum(const uint8_t* header) {
  // The checksum bytes are treated as spaces
  // ' ' = 32, 32x8 = 256
  int sum = 256;
  for (int i = 0; i < 148; i++)
    sum += header[i];

  for (int i = 156; i < 512; i++)
    sum += header[i];

  return sum;
}

// Parse an octal number from a fixed-width tar header field. Leading spaces are skipped and parsing stops at the first
// NUL or space, as tar writers do. Returns false if the field holds anything else (e.g. GNU base-256 encoding, which
// sets the high bit of the first byte), so callers never read past the field the way strtol would.
bool ParseOctal(const uint8_t* field, size_t width, uint64_t* out) {
  size_t i = 0;
  while (i < width && field[i] == ' ')
    i++;
  uint64_t value = 0;
  bool any_digit = false;
  for (; i < width; i++) {
    uint8_t c = field[i];
    if (c == 0 || c == ' ')
      break;
    if (c < '0' || c > '7')
      return false;
    if (value > (UINT64_MAX >> 3))
      return false;
    value = (value << 3) | (c - '0');
    any_digit = true;
  }
  if (!any_digit)
    return false;
  *out = value;
  return true;
}

bool HeaderChecksumMatches(const uint8_t* header) {
  uint64_t stored = 0;
  return ParseOctal(header + 148, 8, &stored) && stored == static_cast<uint64_t>(CalcChecksum(header));
}

// Full entry name: the name field is only NUL-terminated when shorter than 100 bytes, and ustar archives keep the
// leading part of long paths in a separate prefix field.
string EntryName(const uint8_t* header) {
  const char* name = reinterpret_cast<const char*>(header);
  string result(name, strnlen(name, 100));
  if (memcmp(header + 257, "ustar", 5) == 0) {
    const char* prefix = reinterpret_cast<const char*>(header + 345);
    size_t prefix_len = strnlen(prefix, 155);
    if (prefix_len)
      result = string(prefix, prefix_len) + "/" + result;
  }
  return result;
}

bool IsRegularFile(uint8_t type) {
  return type == 0 || type == '0';
}

// The end of the last non-zero byte. A zero block at or after it starts the end-of-archive padding; a zero block
// before it is followed by more data (e.g. archives concatenated with cat), which must be kept.
const uint8_t* ContentEnd(const uint8_t* data, size_t size) {
  const uint8_t* end = data + size;
  while (end > data && end[-1] == 0)
    end--;
  return end;
}

// Walk the whole archive read-only and make sure every entry's data lies inside the buffer. Leanify() rewrites the
// archive in place, so it must never start on an archive it cannot finish.
bool ValidateArchive(const uint8_t* data, size_t size) {
  const uint8_t* p = data;
  const uint8_t* end = data + size;
  const uint8_t* content_end = ContentEnd(data, size);
  while (static_cast<size_t>(end - p) >= kBlockSize) {
    if (CalcChecksum(p) == 256) {
      if (p >= content_end)
        return true;  // end-of-archive marker
      // Leanify() copies zero blocks followed by more data verbatim.
      p += kBlockSize;
      continue;
    }
    if (!HeaderChecksumMatches(p)) {
      // Leanify() copies such blocks verbatim, one block at a time.
      p += kBlockSize;
      continue;
    }
    uint64_t entry_size = 0;
    if (!ParseOctal(p + 124, 12, &entry_size))
      return false;
    p += kBlockSize;
    uint64_t aligned = RoundUp(entry_size, kBlockSize);
    if (aligned < entry_size || aligned > static_cast<uint64_t>(end - p))
      return false;
    p += aligned;
  }
  return p == end;
}

}  // namespace

Tar::Tar(void* p, size_t s, int depth) : Format(p, s, depth) {
  // check file size first
  is_valid_ = s > kBlockSize && s % kBlockSize == 0 && HeaderChecksumMatches(fp_) && ValidateArchive(fp_, s);
}

size_t Tar::Leanify(size_t size_leanified /*= 0*/) {
  if (!is_valid_)
    return Format::Leanify(size_leanified);

  uint8_t* p_read = fp_;
  // Everything before the original end of the archive may be written once it has been read.
  uint8_t* const read_end = fp_ + size_;
  // Computed before anything is written.
  const uint8_t* const content_end = ContentEnd(fp_, size_);
  fp_ -= size_leanified;
  uint8_t* p_write = fp_;

  while (static_cast<size_t>(read_end - p_read) >= kBlockSize) {
    int checksum = CalcChecksum(p_read);
    // 256 means the record is all 0
    if (checksum == 256) {
      if (p_read >= content_end)
        break;
      // Padding between concatenated archives: keep it, the data after it is still part of the file.
      memmove(p_write, p_read, kBlockSize);
      p_read += kBlockSize;
      p_write += kBlockSize;
      continue;
    }

    memmove(p_write, p_read, kBlockSize);
    p_read += kBlockSize;

    if (!HeaderChecksumMatches(p_write)) {
      LogError("Checksum does not match!");
      p_write += kBlockSize;
      continue;
    }

    char type = *(p_write + 156);
    uint64_t original_size = 0;
    ParseOctal(p_write + 124, 12, &original_size);  // validated by ValidateArchive()
    // align to 512
    size_t size_aligned = RoundUp(original_size, kBlockSize);
    if (original_size) {
      if (IsRegularFile(type) && CanRecurse()) {
        string filename = EntryName(p_write);
        PrintFileName(filename, depth_ + 1);

        size_t new_size = LeanifyFile(p_read, original_size, p_read - p_write - kBlockSize, filename, depth_ + 1);
        if (new_size < original_size) {
          // write new size
          snprintf(reinterpret_cast<char*>(p_write) + 124, 12, "%011llo", static_cast<unsigned long long>(new_size));
        }
        // update checksum
        snprintf(reinterpret_cast<char*>(p_write) + 148, 8, "%07o", CalcChecksum(p_write));

        size_t new_size_aligned = RoundUp(new_size, kBlockSize);
        // make sure the rest space is all 0
        memset(p_write + kBlockSize + new_size, 0, new_size_aligned - new_size);
        p_write += new_size_aligned;
      } else {
        // other type, just move it
        memmove(p_write + kBlockSize, p_read, size_aligned);
        p_write += size_aligned;
      }
      p_read += size_aligned;
    }
    p_write += kBlockSize;
  }

  // Terminate with up to 2 zero-filled records, but never grow: an archive that had no room for them before keeps
  // only what fits in its original size. (fp_ has moved back by size_leanified: the limit is fp_ + size_, not
  // read_end, or an archive inside a container would grow by up to size_leanified bytes.)
  size_t trailer = std::min(kTrailerSize, static_cast<size_t>(fp_ + size_ - p_write));
  memset(p_write, 0, trailer);
  size_ = p_write + trailer - fp_;
  return size_;
}
