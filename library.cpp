#include "library.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <SHA1/sha1.hpp>

#include "bytes.h"
#include "fileio.h"

namespace {

// Entry layout: magic | payload size (uint64, little endian) | SHA-1 of the payload (40 hex chars) | payload.
// Load() accepts an entry only if all of it checks out, so a truncated or otherwise damaged entry (interrupted
// write, concurrent writers, disk errors) is treated as a cache miss instead of being written over the user's file.
constexpr char kEntryMagic[8] = { 'L', 'N', 'F', 'Y', 'L', 'I', 'B', '1' };
constexpr size_t kHashHexSize = SHA1_HEX_SIZE - 1;
constexpr size_t kEntryHeaderSize = sizeof(kEntryMagic) + 8 + kHashHexSize;

// Bump this whenever the cache format or hashing scheme changes so that previously-written (potentially poisoned)
// entries are never reused.
constexpr char kLibraryVersion[] = "leanify-lib-v3";

// sha1::add takes a uint32_t size, so feed larger inputs in chunks.
void AddData(sha1& hash, const void* data, size_t size) {
  const uint8_t* p = static_cast<const uint8_t*>(data);
  constexpr size_t kChunk = 1u << 30;
  while (size > 0) {
    uint32_t n = static_cast<uint32_t>(std::min(size, kChunk));
    hash.add(p, n);
    p += n;
    size -= n;
  }
}

// Finalizes |hash| and returns it as 40 hex characters. SHA-1 must be finalized before it is read: otherwise the
// last incomplete block and the message length are not mixed in, and inputs sharing a prefix collide.
std::string FinishHex(sha1& hash) {
  hash.finalize();
  char hex[SHA1_HEX_SIZE];
  hash.print_hex(hex);
  return std::string(hex, kHashHexSize);
}

std::string HashHex(const void* data, size_t size) {
  sha1 hash;
  AddData(hash, data, size);
  return FinishHex(hash);
}

// Entries live in <directory>/<first two hex digits>/<hash>.
class DirectoryStorage {
 public:
  explicit DirectoryStorage(const std::string& library) {
    if (library == "*")
      directory_ = std::filesystem::temp_directory_path() / "leanify_library";
    else
      directory_ = PathFromUtf8(library);
    name_ = PathToUtf8(directory_);
    std::filesystem::create_directories(directory_);
    if (!std::filesystem::is_directory(directory_))
      throw std::runtime_error("Library directory does not exist: " + name_);
  }

  LibraryEntry GetEntry(const void* data, size_t size, const char* tag) const {
    sha1 hash;
    hash.add(kLibraryVersion);
    hash.add(tag);
    // Terminate the tag so that (tag, data) pairs cannot run into each other.
    hash.add(static_cast<uint8_t>(0));
    AddData(hash, data, size);
    const std::string key = FinishHex(hash);

    auto bucket = directory_ / key.substr(0, 2);
    std::filesystem::create_directories(bucket);
    return LibraryEntry(bucket / key);
  }

  const std::string& name() const { return name_; }

 private:
  std::filesystem::path directory_;
  std::string name_;  // directory_ as UTF-8, for messages
};

std::unique_ptr<DirectoryStorage> storage;

}  // namespace

LibraryEntry::LibraryEntry(std::filesystem::path path) : path_(std::move(path)) {}

bool LibraryEntry::Exists() const {
  return std::filesystem::exists(path_);
}

void LibraryEntry::Save(const void* data, size_t size) {
  std::vector<uint8_t> entry(kEntryHeaderSize + size);
  uint8_t* p = entry.data();
  std::memcpy(p, kEntryMagic, sizeof(kEntryMagic));
  p += sizeof(kEntryMagic);
  WriteLE64(p, size);
  p += 8;
  std::memcpy(p, HashHex(data, size).data(), kHashHexSize);
  p += kHashHexSize;
  if (size)
    std::memcpy(p, data, size);
  WriteFile(path_, entry.data(), entry.size());
}

size_t LibraryEntry::Load(void* data, size_t max_size) const {
  auto content = ReadFile(path_);
  if (!content || content->size() < kEntryHeaderSize ||
      std::memcmp(content->data(), kEntryMagic, sizeof(kEntryMagic)) != 0)
    return 0;
  const uint8_t* p = content->data() + sizeof(kEntryMagic);
  uint64_t size = ReadLE64(p);
  p += 8;
  // An entry is the result of leanifying exactly this input, so it can never be larger than it.
  if (size == 0 || size > max_size || size != content->size() - kEntryHeaderSize)
    return 0;
  const uint8_t* payload = content->data() + kEntryHeaderSize;
  if (std::memcmp(HashHex(payload, size).data(), p, kHashHexSize) != 0)
    return 0;
  std::memcpy(data, payload, size);
  return size;
}

void Library::Initialize(const std::string& library) {
  storage = std::make_unique<DirectoryStorage>(library);
}

std::optional<LibraryEntry> Library::GetEntry(const void* data, size_t size, const char* tag) {
  if (!storage)
    return std::nullopt;
  return storage->GetEntry(data, size, tag);
}

const std::string& Library::GetStorageName() {
  static const std::string none = "None";
  return storage ? storage->name() : none;
}
