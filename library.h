#ifndef LIBRARY_H_
#define LIBRARY_H_

#include <filesystem>
#include <optional>
#include <string>

class LibraryEntry {
 private:
  std::filesystem::path _path;

 public:
  explicit LibraryEntry(std::filesystem::path path);

  bool isExists() const;
  void Save(const void* data, size_t dataSize);
  size_t Load(void* data, size_t dataSize) const;
};

class Library {
 public:
  // |library| is a UTF-8 directory path, or "*" for a directory in the system temp folder.
  static void Initialize(const std::string& library);
  static std::optional<LibraryEntry> GetEntry(void* data, size_t dataSize, const char* tag);
  // The library directory as UTF-8.
  static const std::string& GetStorageName();
};

#endif