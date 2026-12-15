#include "woff.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include "../bytes.h"
#include "../leanify.h"
#include "../log.h"

const uint8_t Woff::header_magic[] = { 'w', 'O', 'F', 'F' };

namespace {

// WOFF header field offsets.
constexpr size_t kLength = 8;
constexpr size_t kNumTables = 12;
constexpr size_t kMetaOffset = 24;
constexpr size_t kMetaLength = 28;
constexpr size_t kMetaOrigLength = 32;
constexpr size_t kPrivOffset = 36;
constexpr size_t kPrivLength = 40;
constexpr size_t kHeaderSize = 44;
// Table directory entry: tag, offset, compLength, origLength, origChecksum.
constexpr size_t kEntrySize = 20;

// A region of the file after the table directory: a font table, the metadata block or the private data block.
struct Block {
  enum Kind { kTable, kMeta, kPriv } kind;
  size_t entry;          // table directory entry (kTable)
  uint32_t offset;
  uint32_t length;       // stored length
  uint32_t orig_length;  // uncompressed length (kTable, kMeta)
};

uint32_t Align4(uint64_t n) {
  return static_cast<uint32_t>((n + 3) & ~uint64_t{3});
}

// Returns the smallest stored form of a block of |length| bytes whose uncompressed size is |orig_length| (equal when
// it is stored uncompressed): a zopfli zlib stream, or empty to keep the block as it is.
MallocBuffer Recompress(const uint8_t* data, uint32_t length, uint32_t orig_length, bool may_store) {
  if (GetOptions().fast)
    return {};
  MallocBuffer uncompressed;
  const uint8_t* raw = data;
  if (length != orig_length || !may_store) {
    if (!Inflate(data, length, /*zlib=*/true, &uncompressed) || uncompressed.size != orig_length) {
      VerbosePrint("WOFF block does not decompress to its length, kept as is.");
      return {};
    }
    raw = uncompressed.get();
  }
  MallocBuffer compressed = ZopfliZlib(raw, orig_length);
  // A compressed table must be smaller than the uncompressed one (equal lengths mean "stored").
  if (compressed.size >= length || (may_store && compressed.size >= orig_length))
    return {};
  return compressed;
}

}  // namespace

size_t Woff::Leanify(size_t size_leanified /*= 0*/) {
  // Validate everything before writing.
  if (size_ < kHeaderSize || ReadBE32(fp_ + kLength) != size_) {
    VerbosePrint("WOFF length does not match the file, skip.");
    return Format::Leanify(size_leanified);
  }
  const uint16_t num_tables = ReadBE16(fp_ + kNumTables);
  const uint64_t directory_end = kHeaderSize + uint64_t{num_tables} * kEntrySize;
  if (num_tables == 0 || directory_end > size_) {
    VerbosePrint("WOFF table directory out of range, skip.");
    return Format::Leanify(size_leanified);
  }

  std::vector<Block> blocks;
  for (size_t i = 0; i < num_tables; i++) {
    const uint8_t* entry = fp_ + kHeaderSize + i * kEntrySize;
    blocks.push_back({ Block::kTable, i, ReadBE32(entry + 4), ReadBE32(entry + 8), ReadBE32(entry + 12) });
    if (blocks.back().length > blocks.back().orig_length) {
      VerbosePrint("WOFF table larger than its uncompressed size, skip.");
      return Format::Leanify(size_leanified);
    }
  }
  const uint32_t meta_offset = ReadBE32(fp_ + kMetaOffset);
  const uint32_t meta_length = ReadBE32(fp_ + kMetaLength);
  if (meta_offset || meta_length)
    blocks.push_back({ Block::kMeta, 0, meta_offset, meta_length, ReadBE32(fp_ + kMetaOrigLength) });
  const uint32_t priv_offset = ReadBE32(fp_ + kPrivOffset);
  const uint32_t priv_length = ReadBE32(fp_ + kPrivLength);
  if (priv_offset || priv_length)
    blocks.push_back({ Block::kPriv, 0, priv_offset, priv_length, priv_length });

  std::sort(blocks.begin(), blocks.end(), [](const Block& a, const Block& b) { return a.offset < b.offset; });
  uint64_t previous_end = directory_end;
  for (const Block& b : blocks) {
    // Blocks start 4-byte aligned, after the directory, and neither overlap nor run past the end.
    if (b.offset % 4 != 0 || b.offset < previous_end || uint64_t{b.offset} + b.length > size_ || b.length == 0) {
      VerbosePrint("WOFF block offsets are invalid, skip.");
      return Format::Leanify(size_leanified);
    }
    previous_end = uint64_t{b.offset} + b.length;
  }

  // Rewrite. Each block is read before anything at or after its position is written: blocks only shrink, and
  // since every original offset is 4-byte aligned, so is every new one at or below it.
  uint8_t* const out = fp_ - size_leanified;
  if (size_leanified)
    memmove(out, fp_, directory_end);
  uint32_t write_pos = static_cast<uint32_t>(directory_end);
  for (size_t i = 0; i < blocks.size(); i++) {
    Block& b = blocks[i];
    const uint64_t original_end = uint64_t{b.offset} + b.length;
    const uint32_t new_offset = Align4(write_pos);
    memset(out + write_pos, 0, new_offset - write_pos);

    MallocBuffer compressed;
    if (b.kind == Block::kTable)
      compressed = Recompress(fp_ + b.offset, b.length, b.orig_length, /*may_store=*/true);
    else if (b.kind == Block::kMeta)
      compressed = Recompress(fp_ + b.offset, b.length, b.orig_length, /*may_store=*/false);
    if (compressed.size) {
      memcpy(out + new_offset, compressed.get(), compressed.size);
      b.length = static_cast<uint32_t>(compressed.size);
    } else {
      memmove(out + new_offset, fp_ + b.offset, b.length);
    }
    b.offset = new_offset;
    write_pos = new_offset + b.length;
    // Font tables are padded to 4 bytes, and so is the metadata block when private data follows. The private data
    // block, last in the file, is not. The last block is only padded when the input was: otherwise the padding could
    // run past the end of the input when nothing shrinks.
    const bool last = i + 1 == blocks.size();
    if ((b.kind == Block::kTable || !last) && (!last || Align4(original_end) <= size_)) {
      const uint32_t padded = Align4(write_pos);
      memset(out + write_pos, 0, padded - write_pos);
      write_pos = padded;
    }
  }

  for (const Block& b : blocks) {
    if (b.kind == Block::kTable) {
      uint8_t* entry = out + kHeaderSize + b.entry * kEntrySize;
      WriteBE32(entry + 4, b.offset);
      WriteBE32(entry + 8, b.length);
    } else if (b.kind == Block::kMeta) {
      WriteBE32(out + kMetaOffset, b.offset);
      WriteBE32(out + kMetaLength, b.length);
    } else {
      WriteBE32(out + kPrivOffset, b.offset);
    }
  }
  WriteBE32(out + kLength, write_pos);
  return write_pos;
}
