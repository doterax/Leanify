#ifndef LIBRARY_H_
#define LIBRARY_H_

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

// One cached result in the library: the leanified form of one input under one set of options.
class LibraryEntry {
 public:
  explicit LibraryEntry(std::filesystem::path path);

  bool Exists() const;
  // Stores |size| bytes as this entry's result.
  void Save(const void* data, size_t size);
  // Copies the stored result to |data| (at most |max_size| bytes) and returns its size, or 0 when the entry is
  // missing, damaged or larger than |max_size|.
  size_t Load(void* data, size_t max_size) const;

 private:
  std::filesystem::path path_;
};

// The content-addressed cache selected with -l. Without Initialize() there is no library and GetEntry() returns
// nothing.
class Library {
 public:
  // |library| is a UTF-8 directory path, or "*" for a directory in the system temp folder.
  static void Initialize(const std::string& library);
  // The entry for input |data| processed with options described by |tag|.
  static std::optional<LibraryEntry> GetEntry(const void* data, size_t size, const char* tag);
  // The library directory as UTF-8, or "None".
  static const std::string& GetStorageName();
};

#endif  // LIBRARY_H_
