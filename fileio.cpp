#include "fileio.h"

#include <atomic>
#include <cstdio>
#include <fstream>
#include <iostream>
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

using std::cerr;
using std::endl;

std::optional<std::vector<uint8_t>> ReadFile(const std::filesystem::path& filepath) {
  std::error_code ec;
  auto file_size = std::filesystem::file_size(filepath, ec);
  if (ec) {
    cerr << "Error getting file size: " << filepath.string() << ": " << ec.message() << endl;
    return std::nullopt;
  }
  if (file_size == 0)
    return std::vector<uint8_t>{};

  std::ifstream fin(filepath, std::ios::binary);
  if (!fin) {
    cerr << "Error opening file: " << filepath.string() << endl;
    return std::nullopt;
  }

  std::vector<uint8_t> data(static_cast<size_t>(file_size));
  fin.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()));
  if (!fin) {
    cerr << "Error reading file: " << filepath.string() << endl;
    return std::nullopt;
  }
  return data;
}

namespace {

// A temp file name next to |target| that no other file, thread or process uses: "<name>.<random>.leanify-tmp".
// Opened with "x" semantics emulated by checking existence first; the random part makes a race practically
// impossible.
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
      cerr << "Error writing file: " << target.string() << endl;
      return false;
    }
  }
  std::error_code ec;
  std::filesystem::resize_file(target, size, ec);
  if (ec) {
    cerr << "Error truncating file: " << target.string() << ": " << ec.message() << endl;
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
    cerr << "Error renaming file: " << ec.message() << endl;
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
      cerr << "Error resolving symlink: " << filepath.string() << ": " << ec.message() << endl;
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
      cerr << "Error creating temp file: " << tmp.string() << endl;
      return false;
    }
    if (!WriteStream(fout, data, size)) {
      cerr << "Error writing temp file: " << tmp.string() << endl;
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

std::vector<std::filesystem::path> CollectFiles(const std::filesystem::path& path, bool* ok) {
  *ok = true;
  std::vector<std::filesystem::path> files;
  std::error_code ec;

  if (std::filesystem::is_directory(path, ec)) {
    for (const auto& entry : std::filesystem::recursive_directory_iterator(path, ec)) {
      // Symlinks found while traversing are skipped: their targets are either inside the tree already or are files
      // the user did not ask to modify.
      if (!entry.is_symlink() && entry.is_regular_file())
        files.push_back(entry.path());
    }
    if (ec) {
      cerr << "Error traversing directory: " << path.string() << ": " << ec.message() << endl;
      *ok = false;
    }
  } else if (std::filesystem::is_regular_file(path, ec)) {
    files.push_back(path);
  } else {
    // Could be a glob or non-existent path
    cerr << "Path not found or not a regular file: " << path.string() << endl;
    *ok = false;
  }
  return files;
}
