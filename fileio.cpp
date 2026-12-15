#include "fileio.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <random>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "log.h"


std::optional<std::vector<uint8_t>> ReadFile(const std::filesystem::path& filepath) {
  std::error_code ec;
  auto file_size = std::filesystem::file_size(filepath, ec);
  if (ec) {
    LogError("Error getting file size: ", PathToUtf8(filepath), ": ", ec.message());
    return std::nullopt;
  }
  if (file_size == 0)
    return std::vector<uint8_t>{};

  std::ifstream fin(filepath, std::ios::binary);
  if (!fin) {
    LogError("Error opening file: ", PathToUtf8(filepath));
    return std::nullopt;
  }

  std::vector<uint8_t> data(static_cast<size_t>(file_size));
  fin.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!fin) {
    LogError("Error reading file: ", PathToUtf8(filepath));
    return std::nullopt;
  }
  return data;
}

namespace {

// A temp file name next to |target| that no other file, thread or process uses: "<name>.<random>.leanify-tmp".
// The name is only checked not to exist; the file is not created exclusively, so another process could still take
// the same name in between. The random, per-process seeded part makes that practically impossible.
std::filesystem::path UniqueTempPath(const std::filesystem::path& target) {
  static std::atomic<uint64_t> counter{ 0 };
  static const uint64_t seed = [] {
    std::random_device rd;
    return (static_cast<uint64_t>(rd()) << 32) ^ rd();
  }();
  std::error_code ec;
  for (;;) {
    uint64_t n = seed ^ (counter.fetch_add(1) * 0x9E3779B97F4A7C15ull);
    char suffix[40];
    snprintf(suffix, sizeof(suffix), ".%016llx.leanify-tmp", static_cast<unsigned long long>(n));
    auto tmp = target;
    tmp += suffix;
    if (!std::filesystem::exists(tmp, ec))
      return tmp;
  }
}

bool WriteStream(std::ostream& out, const uint8_t* data, size_t size) {
  out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
  out.flush();
  return static_cast<bool>(out);
}

// Overwrite the file's contents without replacing the file itself. Used for hard-linked files, where replacing the
// file would split it off from its other links.
bool WriteInPlace(const std::filesystem::path& target, const uint8_t* data, size_t size) {
  {
    std::fstream f(target, std::ios::in | std::ios::out | std::ios::binary);
    if (!f || !WriteStream(f, data, size)) {
      LogError("Error writing file: ", PathToUtf8(target));
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::resize_file(target, size, ec);
  if (ec) {
    LogError("Error truncating file: ", PathToUtf8(target), ": ", ec.message());
    return false;
  }
  return true;
}

// Give |tmp| the permission bits (and on POSIX the owner) of |target|, so that replacing |target| does not change
// who can read the file.
void CopyFileAttributes(const std::filesystem::path& target, const std::filesystem::path& tmp) {
  std::error_code ec;
  auto perms = std::filesystem::status(target, ec).permissions();
  if (!ec)
    std::filesystem::permissions(tmp, perms, std::filesystem::perm_options::replace, ec);
#ifndef _WIN32
  struct stat st;
  if (stat(target.c_str(), &st) == 0) {
    // Best effort: only succeeds when running as root or when nothing changes.
    if (chown(tmp.c_str(), st.st_uid, st.st_gid) != 0) {
      // ignore
    }
  }
#endif
}

bool ReplaceWith(const std::filesystem::path& target, const std::filesystem::path& tmp) {
#ifdef _WIN32
  // ReplaceFileW keeps the target's attributes, ACLs, alternate data streams and creation time.
  if (ReplaceFileW(target.c_str(), tmp.c_str(), nullptr, REPLACEFILE_IGNORE_MERGE_ERRORS, nullptr, nullptr))
    return true;
#endif
  std::error_code ec;
  std::filesystem::rename(tmp, target, ec);
  if (ec) {
    LogError("Error renaming file: ", ec.message());
    return false;
  }
  return true;
}

}  // namespace

bool WriteFile(const std::filesystem::path& filepath, const uint8_t* data, size_t size) {
  std::error_code ec;
  // Write through symlinks to the file they point to instead of replacing the link with a regular file.
  std::filesystem::path target = filepath;
  if (std::filesystem::is_symlink(filepath, ec)) {
    target = std::filesystem::canonical(filepath, ec);
    if (ec) {
      LogError("Error resolving symlink: ", PathToUtf8(filepath), ": ", ec.message());
      return false;
    }
  }

  const bool exists = std::filesystem::exists(target, ec);
  if (exists && std::filesystem::hard_link_count(target, ec) > 1 && !ec)
    return WriteInPlace(target, data, size);

  // Write to a temp file, then replace the target with it, so that the target is never left half-written.
  const auto tmp = UniqueTempPath(target);
  {
    std::ofstream fout(tmp, std::ios::binary);
    if (!fout) {
      LogError("Error creating temp file: ", PathToUtf8(tmp));
      return false;
    }
    if (!WriteStream(fout, data, size)) {
      LogError("Error writing temp file: ", PathToUtf8(tmp));
      fout.close();
      std::filesystem::remove(tmp, ec);
      return false;
    }
  }

  if (exists)
    CopyFileAttributes(target, tmp);

  if (!ReplaceWith(target, tmp)) {
    std::filesystem::remove(tmp, ec);
    return false;
  }
  return true;
}

std::filesystem::path PathFromUtf8(std::string_view utf8) {
  return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string PathToUtf8(const std::filesystem::path& path) {
  std::u8string utf8 = path.u8string();
  return std::string(utf8.begin(), utf8.end());
}
