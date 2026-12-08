#include "zip.h"

#include <algorithm>
#include <cstdint>
#include <iostream>
#include <string>
#include <vector>

#include <zopflipng/lodepng/lodepng.h>

#include "../log.h"
#include "../leanify.h"
#include "../utils.h"
#include "../options.h"

using std::string;
using std::vector;

const uint8_t Zip::header_magic[] = { 0x50, 0x4B, 0x03, 0x04 };

namespace {

PACK(struct LocalHeader {
  uint8_t magic[4];
  uint16_t version_needed;
  uint16_t flag;
  uint16_t compression_method;
  uint16_t last_mod_time;
  uint16_t last_mod_date;
  uint32_t crc32;
  uint32_t compressed_size;
  uint32_t uncompressed_size;
  uint16_t filename_len;
  uint16_t extra_field_len;
});

PACK(struct CDHeader {
  uint8_t magic[4] = { 0x50, 0x4B, 0x01, 0x02 };
  uint16_t version_made_by;
  uint16_t version_needed;
  uint16_t flag;
  uint16_t compression_method;
  uint16_t last_mod_time;
  uint16_t last_mod_date;
  uint32_t crc32;
  uint32_t compressed_size;
  uint32_t uncompressed_size;
  uint16_t filename_len;
  uint16_t extra_field_len;
  uint16_t comment_len;
  uint16_t disk_file_start;
  uint16_t internal_file_attributes;
  uint32_t external_file_attributes;
  uint32_t local_header_offset;
});

PACK(struct EOCD {
  uint8_t magic[4] = { 0x50, 0x4B, 0x05, 0x06 };
  uint16_t disk_num;
  uint16_t disk_cd_start;
  uint16_t num_records;
  uint16_t num_records_total;
  uint32_t cd_size;
  uint32_t cd_offset;
  uint16_t comment_len;
});

// End offset of an entry's data, counting the local header, file name and extra field.
uint64_t LocalEntryEnd(uint64_t local_offset, const LocalHeader& local_header, const CDHeader& cd_header) {
  return local_offset + sizeof(LocalHeader) + local_header.filename_len + local_header.extra_field_len +
         cd_header.compressed_size;
}

bool GetCDHeaders(const uint8_t* fp, size_t size, const EOCD& eocd, size_t zip_offset, vector<CDHeader>* out_cd_headers,
                  size_t* out_base_offset) {
  vector<CDHeader> cd_headers;
  size_t base_offset = 0;
  // Copy cd headers to vector
  const uint8_t* p_cdheader = fp + eocd.cd_offset;
  const uint8_t* cd_end = p_cdheader + eocd.cd_size;
  for (int i = 0; i < eocd.num_records; i++) {
    CDHeader cd_header;
    if (p_cdheader + sizeof(CDHeader) > cd_end)
      return false;
    if (memcmp(p_cdheader, cd_header.magic, sizeof(cd_header.magic)) != 0) {
      // The offset might be relative to the first local file header instead of the beginning of the file.
      if (i != 0 || cd_end + zip_offset > fp + size ||
          memcmp(p_cdheader + zip_offset, cd_header.magic, sizeof(cd_header.magic)) != 0) {
        return false;
      }
      // This is indeed the case, set the |base_offset| to |zip_offset| and move pointer forward.
      base_offset = zip_offset;
      p_cdheader += base_offset;
      cd_end += base_offset;
    }
    memcpy(&cd_header, p_cdheader, sizeof(CDHeader));
    // The file name in the central directory must lie inside it.
    if (p_cdheader + sizeof(CDHeader) + cd_header.filename_len > cd_end)
      return false;

    // Check if local header magic matches.
    const uint64_t local_offset = static_cast<uint64_t>(base_offset) + cd_header.local_header_offset;
    if (local_offset + sizeof(LocalHeader) > size ||
        memcmp(fp + local_offset, Zip::header_magic, sizeof(Zip::header_magic)) != 0) {
      return false;
    }
    const uint8_t* p_local_header = fp + local_offset;
    LocalHeader local_header;
    memcpy(&local_header, p_local_header, sizeof(LocalHeader));
    // The whole entry (local header, name, extra field and data) must lie inside the file. Without a data descriptor
    // the local header must agree with the central directory about the data size.
    if (!(local_header.flag & 8) && local_header.compressed_size != cd_header.compressed_size)
      return false;
    // It must also end before the central directory: the rewrite writes a new central directory right after the last
    // entry, so an entry reaching into the old one would make the result larger than the input.
    const uint64_t entry_end = LocalEntryEnd(local_offset, local_header, cd_header);
    if (entry_end > size || entry_end > static_cast<uint64_t>(base_offset) + eocd.cd_offset)
      return false;
    // Check if file name matches.
    if (local_header.filename_len != cd_header.filename_len ||
        memcmp(p_local_header + sizeof(LocalHeader), p_cdheader + sizeof(CDHeader), cd_header.filename_len) != 0)
      return false;

    p_cdheader += sizeof(CDHeader) + cd_header.filename_len + cd_header.extra_field_len + cd_header.comment_len;
    if (p_cdheader > cd_end)
      return false;
    cd_headers.push_back(cd_header);
  }
  std::sort(cd_headers.begin(), cd_headers.end(),
            [](const CDHeader& a, const CDHeader& b) { return a.local_header_offset < b.local_header_offset; });
  // Check if there's any overlaps.
  for (size_t i = 1; i < cd_headers.size(); i++) {
    const uint64_t prev_offset = static_cast<uint64_t>(base_offset) + cd_headers[i - 1].local_header_offset;
    LocalHeader prev_local;
    memcpy(&prev_local, fp + prev_offset, sizeof(LocalHeader));
    if (LocalEntryEnd(prev_offset, prev_local, cd_headers[i - 1]) >
        static_cast<uint64_t>(base_offset) + cd_headers[i].local_header_offset) {
      return false;
    }
  }

  *out_cd_headers = std::move(cd_headers);
  *out_base_offset = base_offset;
  return true;
}

// Finds the end of central directory record and reads the central directory it points to. A ZIP may contain the
// EOCD signature by chance (in a comment or in stored data), so candidates are tried from the end of the file until
// one whose central directory checks out. |data_end| is set to the end of the region the entries must lie in: the
// end of the file, or the first rejected EOCD candidate after the accepted one.
bool FindCentralDirectory(const uint8_t* fp, size_t size, size_t zip_offset, EOCD* eocd, vector<CDHeader>* cd_headers,
                          size_t* base_offset, const uint8_t** data_end) {
  const uint8_t* p_end = fp + size;
  // smallest possible location of EOCD if there's a 64K comment
  const uint8_t* p_searchstart = std::max(fp, p_end - 65535 - sizeof(eocd->magic));
  const uint8_t* p_eocd = nullptr;
  while (true) {
    if (p_eocd != nullptr) {
      LogError("Warning: Found EOCD at 0x", std::hex, p_eocd - fp, std::dec, ", but it's invalid.");
      p_end = p_eocd;
    }
    p_eocd = std::find_end(p_searchstart, p_end, eocd->magic, std::end(eocd->magic));
    if (p_eocd == p_end) {
      LogError("EOCD not found!");
      return false;
    }

    if (p_eocd + sizeof(EOCD) > p_end)
      continue;

    memcpy(eocd, p_eocd, sizeof(EOCD));
    const uint8_t* cd_end = fp + eocd->cd_offset + eocd->cd_size;
    if (cd_end > p_eocd)
      continue;

    // Try to get all CD headers using this EOCD, if everything checks out then proceed.
    if (GetCDHeaders(fp, size, *eocd, zip_offset, cd_headers, base_offset)) {
      *data_end = p_end;
      return true;
    }
  }
}

// Records an entry's new data in both of its headers.
void SetEntryData(LocalHeader* local_header, CDHeader* cd_header, uint32_t crc32, uint32_t compressed_size,
                  uint32_t uncompressed_size) {
  cd_header->crc32 = local_header->crc32 = crc32;
  cd_header->compressed_size = local_header->compressed_size = compressed_size;
  cd_header->uncompressed_size = local_header->uncompressed_size = uncompressed_size;
}

void SetEntryMethod(LocalHeader* local_header, CDHeader* cd_header, uint16_t method) {
  cd_header->compression_method = local_header->compression_method = method;
}

// Writes the leanified data of one entry to |p_write| (its input is at |p_read|, at or after |p_write|) and updates
// both headers. The entry then occupies local_header->compressed_size bytes at |p_write|.
void LeanifyEntryData(LocalHeader* local_header, CDHeader* cd_header, uint8_t* p_read, uint8_t* p_write,
                      const string& filename, int depth) {
  // Encrypted entries must be copied verbatim whatever the method: their data is ciphertext, and the CRC
  // describes the plaintext (ZipCrypto also uses it to check the password), so it must not be recomputed.
  if (local_header->flag & 1) {
    memmove(p_write, p_read, local_header->compressed_size);
    return;
  }

  // If the method is store, just Leanify the embedded file
  // don't try to change it to deflate, it might break some file.
  if (local_header->compression_method == 0) {
    // method is store
    if (local_header->compressed_size) {
      uint32_t new_size = LeanifyFile(p_read, local_header->compressed_size, p_read - p_write, filename, depth + 1);
      SetEntryData(local_header, cd_header, lodepng_crc32(p_write, new_size), new_size, new_size);
      if (GetOptions().zip.force_deflate) {
        MallocBuffer deflated = ZopfliDeflateRaw(p_write, new_size);
        if (deflated.size < new_size) {
          // switch to deflate
          SetEntryMethod(local_header, cd_header, 8);
          cd_header->compressed_size = local_header->compressed_size = static_cast<uint32_t>(deflated.size);
          memcpy(p_write, deflated.get(), deflated.size);
        }
      }
    }
    return;
  }

  // If unsupported compression method or fast mode, just move it.
  if (local_header->compression_method != 8 || GetOptions().fast) {
    memmove(p_write, p_read, local_header->compressed_size);
    return;
  }

  // Switch from deflate to store for empty file.
  if (local_header->uncompressed_size == 0) {
    SetEntryMethod(local_header, cd_header, 0);
    cd_header->compressed_size = local_header->compressed_size = 0;
    return;
  }

  // decompress
  MallocBuffer decompressed;
  if (!Inflate(p_read, local_header->compressed_size, /*zlib=*/false, &decompressed) ||
      decompressed.size != local_header->uncompressed_size ||
      local_header->crc32 != lodepng_crc32(decompressed.get(), local_header->uncompressed_size)) {
    LogError("Decompression failed or CRC32 mismatch, skipping this file.");
    memmove(p_write, p_read, local_header->compressed_size);
    return;
  }

  // Leanify uncompressed file
  uint8_t* const decompress_buf = decompressed.get();
  uint32_t new_uncomp_size = LeanifyFile(decompress_buf, decompressed.size, 0, filename, depth + 1);

  // recompress
  MallocBuffer compressed = ZopfliDeflateRaw(decompress_buf, new_uncomp_size);
  const uint32_t new_comp_size = static_cast<uint32_t>(compressed.size);

  // switch to store if deflate makes file larger
  if (new_uncomp_size <= new_comp_size && new_uncomp_size <= local_header->compressed_size) {
    SetEntryMethod(local_header, cd_header, 0);
    SetEntryData(local_header, cd_header, lodepng_crc32(decompress_buf, new_uncomp_size), new_uncomp_size,
                 new_uncomp_size);
    memcpy(p_write, decompress_buf, new_uncomp_size);
  } else if (new_comp_size < local_header->compressed_size) {
    SetEntryData(local_header, cd_header, lodepng_crc32(decompress_buf, new_uncomp_size), new_comp_size,
                 new_uncomp_size);
    memcpy(p_write, compressed.get(), new_comp_size);
  } else {
    memmove(p_write, p_read, local_header->compressed_size);
  }
}

}  // namespace

size_t Zip::Leanify(size_t size_leanified /*= 0*/) {
  uint8_t* first_local_header = std::search(fp_, fp_ + size_, header_magic, std::end(header_magic));
  // The offset of the first local header, we should keep everything before this offset.
  size_t zip_offset = first_local_header - fp_;
  if (zip_offset == size_) {
    LogError("ZIP header magic not found!");
    return Format::Leanify(size_leanified);
  }
  // The offset that all the offsets in the zip file based on (relative to).
  // Should be 0 by default except when we detected that the input file has a base offset.
  size_t base_offset = 0;
  EOCD eocd;
  vector<CDHeader> cd_headers;
  const uint8_t* p_end = nullptr;
  if (!FindCentralDirectory(fp_, size_, zip_offset, &eocd, &cd_headers, &base_offset, &p_end))
    return Format::Leanify(size_leanified);

  uint8_t* fp_w = fp_ - size_leanified;
  uint8_t* fp_w_base = fp_w + base_offset;
  memmove(fp_w, fp_, zip_offset);
  uint8_t* p_write = fp_w + zip_offset;
  // Local file header
  for (CDHeader& cd_header : cd_headers) {
    uint8_t* p_read = fp_ + base_offset + cd_header.local_header_offset;

    cd_header.local_header_offset = p_write - fp_w_base;

    size_t header_size = sizeof(LocalHeader) + cd_header.filename_len;
    // move header
    memmove(p_write, p_read, header_size);
    LocalHeader* local_header = reinterpret_cast<LocalHeader*>(p_write);

    // if Extra field length is not 0, then skip it and set it to 0
    if (local_header->extra_field_len) {
      p_read += local_header->extra_field_len;
      local_header->extra_field_len = 0;
    }

    if (local_header->flag & 8) {
      // set this bit to 0, we don't use data descriptor to save 16 byte
      local_header->flag &= ~8;
      cd_header.flag &= ~8;

      // Use the correct value from central directory
      local_header->crc32 = cd_header.crc32;
      local_header->compressed_size = cd_header.compressed_size;
      local_header->uncompressed_size = cd_header.uncompressed_size;
    }

    string filename(reinterpret_cast<char*>(local_header) + sizeof(LocalHeader), local_header->filename_len);
    // do not output filename if it is a directory
    if ((local_header->compressed_size || local_header->compression_method) && CanRecurse())
      PrintFileName(filename, depth_ + 1);

    p_read += header_size;
    p_write += header_size;

    // Cannot happen: GetCDHeaders checked that every entry ends before the central directory, which comes before
    // p_end. Kept as a guard, since everything written so far could not be undone.
    if (p_read + local_header->compressed_size > p_end) {
      LogError("Compressed size too large: ", local_header->compressed_size);
      break;
    }

    LeanifyEntryData(local_header, &cd_header, p_read, p_write, filename, depth_);
    p_write += local_header->compressed_size;
  }

  // central directory offset
  eocd.cd_offset = p_write - fp_w_base;
  for (CDHeader& cd_header : cd_headers) {
    cd_header.extra_field_len = cd_header.comment_len = 0;

    memcpy(p_write, &cd_header, sizeof(CDHeader));
    p_write += sizeof(CDHeader);
    // Copy the filename from local file header to central directory,
    // the old central directory might have been overwritten already because we sort them.
    memcpy(p_write, fp_w_base + cd_header.local_header_offset + 30, cd_header.filename_len);
    p_write += cd_header.filename_len;
  }

  // Update end of central directory record
  eocd.num_records = eocd.num_records_total = cd_headers.size();
  eocd.cd_size = p_write - fp_w_base - eocd.cd_offset;
  eocd.comment_len = 0;

  memcpy(p_write, &eocd, sizeof(EOCD));

  fp_ -= size_leanified;
  size_ = p_write + sizeof(EOCD) - fp_;
  return size_;
}
