#ifndef FILEIO_H_
#define FILEIO_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Read entire file into a vector. Returns nullopt on error, empty vector for empty files.
std::optional<std::vector<uint8_t>> ReadFile(const std::filesystem::path& filepath);

// Replace the file's contents with |data|: writes a temp file and swaps it in, keeping the original permissions
// (mode and owner; attributes and ACLs on Windows). Writes through symlinks, and overwrites hard-linked files in
// place so that the links are kept. Returns true on success.
bool WriteFile(const std::filesystem::path& filepath, const uint8_t* data, size_t size);

// Conversions between paths and UTF-8 strings. Command-line arguments are UTF-8 on every platform (on Windows they
// come from the wide command line), and paths are converted through char8_t so that MSVC does not use the ANSI code
// page.
std::filesystem::path PathFromUtf8(std::string_view utf8);
std::string PathToUtf8(const std::filesystem::path& path);

// Collect the regular files a command-line argument names: the file itself, every file under a directory (without
// following symlinks or junctions inside it), or, if the path does not exist and contains wildcards, the files and
// directories matching the pattern. Supported wildcards: * and ? within a name, [abc] / [a-z] / [!abc] character
// classes, and ** for any number of directories. Matching is case-insensitive on Windows. |ok| is set to false if the
// path does not exist, matches nothing, or could not be traversed completely.
std::vector<std::filesystem::path> CollectFiles(const std::filesystem::path& path, bool* ok);

// Remove later entries that name the same file as an earlier one (the same path spelled differently, a symlink to it,
// or another hard link), so that no file is processed twice, or twice at the same time with -p.
void RemoveDuplicateFiles(std::vector<std::filesystem::path>* files);

#endif  // FILEIO_H_
