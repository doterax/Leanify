#include "library.h"
#include "fileio.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <filesystem>
#include <vector>

#include <SHA1/sha1.hpp>

namespace {

// Entry layout: magic | payload size (uint64, little endian) | SHA-1 of the payload (40 hex chars) | payload.
// Load() accepts an entry only if all of it checks out, so a truncated or otherwise damaged entry (interrupted
// write, concurrent writers, disk errors) is treated as a cache miss instead of being written over the user's file.
constexpr char kEntryMagic[8] = { 'L', 'N', 'F', 'Y', 'L', 'I', 'B', '1' };
constexpr size_t kHashHexSize = SHA1_HEX_SIZE - 1;
constexpr size_t kEntryHeaderSize = sizeof(kEntryMagic) + 8 + kHashHexSize;

void HashHex(const uint8_t* data, size_t size, char* hex) {
  sha1 hash;
  // Feed the data in chunks to avoid the uint32_t size truncation in sha1::add.
  constexpr size_t kChunk = 1u << 30;
  while (size > 0) {
    uint32_t n = static_cast<uint32_t>(std::min(size, kChunk));
    hash.add(data, n);
    data += n;
    size -= n;
  }
  hash.finalize();
  hash.print_hex(hex);
}

}  // namespace

// --- LibraryEntry implementation ---

LibraryEntry::LibraryEntry(std::filesystem::path path) : _path(std::move(path)) {}

bool LibraryEntry::isExists() const {
  return std::filesystem::exists(_path);
}

void LibraryEntry::Save(const void* data, size_t dataSize) {
  std::vector<uint8_t> entry(kEntryHeaderSize + dataSize);
  uint8_t* p = entry.data();
  std::memcpy(p, kEntryMagic, sizeof(kEntryMagic));
  p += sizeof(kEntryMagic);
  uint64_t size = dataSize;
  for (int i = 0; i < 8; i++)
    *p++ = static_cast<uint8_t>(size >> (8 * i));
  char hex[SHA1_HEX_SIZE];
  HashHex(static_cast<const uint8_t*>(data), dataSize, hex);
  std::memcpy(p, hex, kHashHexSize);
  p += kHashHexSize;
  if (dataSize)
    std::memcpy(p, data, dataSize);
  WriteFile(_path, entry.data(), entry.size());
}

size_t LibraryEntry::Load(void* data, size_t dataSize) const {
  auto content = ReadFile(_path);
  if (!content || content->size() < kEntryHeaderSize ||
      std::memcmp(content->data(), kEntryMagic, sizeof(kEntryMagic)) != 0)
    return 0;
  const uint8_t* p = content->data() + sizeof(kEntryMagic);
  uint64_t size = 0;
  for (int i = 0; i < 8; i++)
    size |= static_cast<uint64_t>(p[i]) << (8 * i);
  p += 8;
  // An entry is the result of leanifying exactly this input, so it can never be larger than it.
  if (size == 0 || size > dataSize || size != content->size() - kEntryHeaderSize)
    return 0;
  const uint8_t* payload = content->data() + kEntryHeaderSize;
  char hex[SHA1_HEX_SIZE];
  HashHex(payload, size, hex);
  if (std::memcmp(hex, p, kHashHexSize) != 0)
    return 0;
  std::memcpy(data, payload, size);
  return size;
}

// --- DirectoryStorage ---

class DirectoryStorage {
 private:
  std::filesystem::path _directory;
  std::string _name;  // _directory as UTF-8, for messages

  LibraryEntry CreateEntry(const std::string& hash) {
    auto firstTwo = std::string(hash, 0, 2);
    auto directory = _directory / firstTwo;
    std::filesystem::create_directories(directory);
    return LibraryEntry(directory / hash);
  }

 public:
  explicit DirectoryStorage(const std::string& pathToDirectory) {
    if (pathToDirectory == "*")
      _directory = std::filesystem::temp_directory_path() / "leanify_library";
    else
      _directory = PathFromUtf8(pathToDirectory);
    _name = PathToUtf8(_directory);
    std::filesystem::create_directories(_directory);
    if (!std::filesystem::is_directory(_directory))
      throw std::runtime_error("Library directory does not exist: " + _name);
  }

  LibraryEntry GetEntry(void* data, size_t dataSize, const char* tag) {
    // Bump this whenever the cache format or hashing scheme changes so that
    // previously-written (potentially poisoned) entries are never reused.
    static constexpr const char kLibraryVersion[] = "leanify-lib-v3";

    sha1 hash;
    hash.add(kLibraryVersion);
    hash.add(tag);
    // Terminate the tag so that (tag, data) pairs cannot run into each other.
    hash.add(static_cast<uint8_t>(0));
    // Feed the data in chunks to avoid the uint32_t size truncation in sha1::add.
    const uint8_t* ptr = static_cast<const uint8_t*>(data);
    constexpr size_t kChunk = 1u << 30;  // 1 GiB, well within uint32_t range
    while (dataSize > 0) {
      uint32_t n = static_cast<uint32_t>(std::min(dataSize, kChunk));
      hash.add(ptr, n);
      ptr += n;
      dataSize -= n;
    }
    // SHA-1 must be finalized before reading the state, otherwise any bytes in
    // the last (incomplete) 64-byte block and the message length are not mixed
    // in, which causes hash collisions between inputs that share a prefix of a
    // multiple of 64 bytes. That manifested as the library cache returning the
    // wrong (cached) output for distinct JSON files.
    hash.finalize();
    char hex[SHA1_HEX_SIZE];
    hash.print_hex(hex);
    return CreateEntry(hex);
  }

  const std::string& GetStorageName() const {
    return _name;
  }
};

static DirectoryStorage* LibraryStorage = nullptr;

void Library::Initialize(const std::string& library) {
  LibraryStorage = new DirectoryStorage(library);
}

std::optional<LibraryEntry> Library::GetEntry(void* data, size_t dataSize, const char* tag) {
  if (!LibraryStorage)
    return std::nullopt;
  return LibraryStorage->GetEntry(data, dataSize, tag);
}

const std::string& Library::GetStorageName() {
  static std::string none = "None";
  return LibraryStorage ? LibraryStorage->GetStorageName() : none;
}