#ifndef FILEIO_H_
#define FILEIO_H_

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

// Read entire file into a vector. Returns nullopt on error, empty vector for empty files.
std::optional<std::vector<uint8_t>> ReadFile(const std::filesystem::path& filepath);

// Replace the file's contents with |data|: writes a temp file and swaps it in, keeping the original permissions
// (mode and owner; attributes and ACLs on Windows). Writes through symlinks, and overwrites hard-linked files in
// place so that the links are kept. Returns true on success.
bool WriteFile(const std::filesystem::path& filepath, const uint8_t* data, size_t size);

// Collect all regular files under a path (recursively for directories). |ok| is set to false if the path does not
// exist or could not be traversed completely.
std::vector<std::filesystem::path> CollectFiles(const std::filesystem::path& path, bool* ok);

#endif  // FILEIO_H_
