#include "file_collector.h"

#include <cctype>
#include <algorithm>
#include <compare>
#include <cwctype>
#include <set>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#else
#include <sys/stat.h>
#endif

#include "fileio.h"
#include "log.h"

namespace {

namespace fs = std::filesystem;
using NativeString = fs::path::string_type;
using NativeChar = NativeString::value_type;

bool HasWildcard(const NativeString& s) {
  return s.find_first_of(fs::path("*?[").native()) != NativeString::npos;
}

NativeChar FoldCase(NativeChar c) {
#ifdef _WIN32
  // NTFS compares names case-insensitively; towlower covers the common cases.
  return static_cast<NativeChar>(towlower(c));
#else
  return c;
#endif
}

// Matches a bracket expression starting at pattern[i] == '['. Returns false if it is not a valid expression (the '['
// is then matched literally); otherwise sets |matched| and moves |i| past the closing ']'.
bool MatchClass(const NativeString& pattern, size_t* i, NativeChar c, bool* matched) {
  size_t j = *i + 1;
  bool negate = j < pattern.size() && (pattern[j] == '!' || pattern[j] == '^');
  if (negate)
    j++;
  bool found = false;
  bool first = true;
  for (; j < pattern.size() && (first || pattern[j] != ']'); j++, first = false) {
    NativeChar lo = FoldCase(pattern[j]), hi = lo;
    if (j + 2 < pattern.size() && pattern[j + 1] == '-' && pattern[j + 2] != ']') {
      hi = FoldCase(pattern[j + 2]);
      j += 2;
    }
    if (lo <= c && c <= hi)
      found = true;
  }
  if (j >= pattern.size())
    return false;
  *matched = found != negate;
  *i = j + 1;
  return true;
}

// Shell-style match of one path component against a pattern with *, ? and [...].
bool MatchName(const NativeString& pattern, const NativeString& name) {
#ifndef _WIN32
  // Like a POSIX shell, wildcards do not match a leading dot (hidden files); the pattern has to spell it out.
  if (!name.empty() && name[0] == '.' && (pattern.empty() || pattern[0] != '.'))
    return false;
#endif
  size_t p = 0, n = 0;
  size_t star_p = NativeString::npos, star_n = 0;
  while (n < name.size()) {
    NativeChar c = FoldCase(name[n]);
    if (p < pattern.size()) {
      if (pattern[p] == '*') {
        star_p = p++;
        star_n = n;
        continue;
      }
      if (pattern[p] == '?') {
        p++;
        n++;
        continue;
      }
      size_t next = p;
      bool matched = false;
      if (pattern[p] == '[' && MatchClass(pattern, &next, c, &matched)) {
        if (matched) {
          p = next;
          n++;
          continue;
        }
      } else if (FoldCase(pattern[p]) == c) {
        p++;
        n++;
        continue;
      }
    }
    // Mismatch: let the last * absorb one more character, if there is one.
    if (star_p == NativeString::npos)
      return false;
    p = star_p + 1;
    n = ++star_n;
  }
  while (p < pattern.size() && pattern[p] == '*')
    p++;
  return p == pattern.size();
}

#ifdef _WIN32
// Junctions and directory symlinks are reparse points; walking into them can loop forever (a junction to a parent) or
// leave the tree the user named. Other reparse points (OneDrive, deduplication) are ordinary directories.
bool IsLinkReparsePoint(const fs::path& path) {
  WIN32_FIND_DATAW data;
  HANDLE find = FindFirstFileW(path.c_str(), &data);
  if (find == INVALID_HANDLE_VALUE)
    return false;
  FindClose(find);
  return (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
         (data.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT || data.dwReserved0 == IO_REPARSE_TAG_SYMLINK);
}
#endif

// A directory entry worth descending into: a real directory, not a symlink or junction.
bool IsWalkableDirectory(const fs::directory_entry& entry) {
  std::error_code ec;
  auto st = entry.symlink_status(ec);
  if (ec || !fs::is_directory(st))
    return false;
#ifdef _WIN32
  if (IsLinkReparsePoint(entry.path()))
    return false;
#endif
  return true;
}

// Depth-first walk in directory order, like recursive_directory_iterator, but an unreadable directory is reported
// and skipped instead of ending the walk (or throwing).
void WalkDirectory(const fs::path& dir, std::vector<fs::path>* files, bool* ok) {
  std::error_code ec;
  fs::directory_iterator it(dir, ec);
  for (; !ec && it != fs::directory_iterator(); it.increment(ec)) {
    const fs::directory_entry& entry = *it;
    std::error_code type_ec;
    auto st = entry.symlink_status(type_ec);
    if (type_ec)
      continue;
    // Symlinks found while traversing are skipped: their targets are either inside the tree already or are files
    // the user did not ask to modify.
    if (fs::is_regular_file(st))
      files->push_back(entry.path());
    else if (IsWalkableDirectory(entry))
      WalkDirectory(entry.path(), files, ok);
  }
  if (ec) {
    LogError("Error traversing directory: ", PathToUtf8(dir), ": ", ec.message());
    *ok = false;
  }
}

// Every directory under |dir|, including itself, for the ** wildcard.
void AddDirectoryTree(const fs::path& dir, std::vector<fs::path>* out) {
  out->push_back(dir);
  std::error_code ec;
  std::vector<fs::path> subdirs;
  for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
    if (IsWalkableDirectory(*it))
      subdirs.push_back(it->path());
  }
  std::sort(subdirs.begin(), subdirs.end());
  for (const auto& sub : subdirs)
    AddDirectoryTree(sub, out);
}

// Expands a pattern one path component at a time. Results come out sorted by name within each directory.
std::vector<fs::path> ExpandPattern(const fs::path& pattern) {
  std::vector<fs::path> current{ pattern.root_path() };
  for (const fs::path& component : pattern.relative_path()) {
    const NativeString& name_pattern = component.native();
    std::vector<fs::path> next;
    for (const fs::path& base : current) {
      if (!HasWildcard(name_pattern)) {
        next.push_back(base / component);
        continue;
      }
      const fs::path dir = base.empty() ? fs::path(".") : base;
      if (name_pattern == fs::path("**").native()) {
        std::vector<fs::path> tree;
        AddDirectoryTree(dir, &tree);
        for (const auto& d : tree)
          next.push_back(base.empty() ? d.lexically_relative(".") : d);
        continue;
      }
      std::vector<fs::path> matches;
      std::error_code ec;
      for (fs::directory_iterator it(dir, ec); !ec && it != fs::directory_iterator(); it.increment(ec)) {
        if (MatchName(name_pattern, it->path().filename().native()))
          matches.push_back(base / it->path().filename());
      }
      std::sort(matches.begin(), matches.end());
      next.insert(next.end(), matches.begin(), matches.end());
    }
    current = std::move(next);
  }
  std::erase_if(current, [](const fs::path& p) {
    std::error_code ec;
    return p.empty() || !fs::exists(p, ec);
  });
  return current;
}

// Adds the files a single existing path stands for. Returns false if it is neither a file nor a directory.
bool AddPath(const fs::path& path, std::vector<fs::path>* files, bool* ok) {
  std::error_code ec;
  if (fs::is_directory(path, ec)) {
    WalkDirectory(path, files, ok);
    return true;
  }
  if (fs::is_regular_file(path, ec)) {
    files->push_back(path);
    return true;
  }
  return false;
}

}  // namespace

std::vector<std::filesystem::path> CollectFiles(const std::filesystem::path& path, bool* ok) {
  *ok = true;
  std::vector<fs::path> files;
  std::error_code ec;

  if (fs::exists(path, ec)) {
    if (!AddPath(path, &files, ok)) {
      LogError("Not a regular file or directory: ", PathToUtf8(path));
      *ok = false;
    }
    return files;
  }

  // Shells on Windows do not expand wildcards, and a quoted pattern reaches us unexpanded elsewhere too. A path that
  // exists is never treated as a pattern, so names containing '[' keep working.
  if (HasWildcard(path.native())) {
    auto matches = ExpandPattern(path);
    if (matches.empty()) {
      LogError("No files match: ", PathToUtf8(path));
      *ok = false;
    }
    for (const auto& match : matches)
      AddPath(match, &files, ok);
    return files;
  }

  LogError("Path not found: ", PathToUtf8(path));
  *ok = false;
  return files;
}

namespace {

// Identifies a file independently of the path used to reach it.
struct FileId {
  uint64_t device = 0;
  uint64_t index_high = 0;
  uint64_t index_low = 0;
  auto operator<=>(const FileId&) const = default;
};

std::optional<FileId> GetFileId(const fs::path& path) {
#ifdef _WIN32
  HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                         nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
  if (h == INVALID_HANDLE_VALUE)
    return std::nullopt;
  BY_HANDLE_FILE_INFORMATION info;
  BOOL got = GetFileInformationByHandle(h, &info);
  CloseHandle(h);
  if (!got)
    return std::nullopt;
  return FileId{ info.dwVolumeSerialNumber, info.nFileIndexHigh, info.nFileIndexLow };
#else
  struct stat st;
  if (stat(path.c_str(), &st) != 0)
    return std::nullopt;
  return FileId{ static_cast<uint64_t>(st.st_dev), 0, static_cast<uint64_t>(st.st_ino) };
#endif
}

}  // namespace

void RemoveDuplicateFiles(std::vector<std::filesystem::path>* files) {
  std::set<FileId> seen_ids;
  std::set<fs::path> seen_paths;
  std::erase_if(*files, [&](const fs::path& path) {
    if (auto id = GetFileId(path))
      return !seen_ids.insert(*id).second;
    // No identity available: fall back to the normalized absolute path.
    std::error_code ec;
    fs::path key = fs::absolute(path, ec).lexically_normal();
    return !seen_paths.insert(ec ? path : key).second;
  });
}

namespace {

// Lowercase (ASCII) extension without the leading dot.
std::string NormalizeExtension(std::string ext) {
  if (!ext.empty() && ext[0] == '.')
    ext.erase(0, 1);
  for (auto& c : ext)
    c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
  return ext;
}

}  // namespace

void FilterByExtension(std::vector<std::filesystem::path>* files, const std::vector<std::string>& include,
                       const std::vector<std::string>& exclude) {
  std::set<std::string> include_set, exclude_set;
  for (const auto& ext : include)
    include_set.insert(NormalizeExtension(ext));
  for (const auto& ext : exclude)
    exclude_set.insert(NormalizeExtension(ext));
  if (include_set.empty() && exclude_set.empty())
    return;

  std::erase_if(*files, [&](const fs::path& path) {
    const std::string ext = NormalizeExtension(PathToUtf8(path.extension()));
    if (!include_set.empty() && !include_set.contains(ext))
      return true;
    return exclude_set.contains(ext);
  });
}
