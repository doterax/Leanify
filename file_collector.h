#ifndef FILE_COLLECTOR_H_
#define FILE_COLLECTOR_H_

#include <filesystem>
#include <vector>

// Collect the regular files a command-line argument names: the file itself, every file under a directory (without
// following symlinks or junctions inside it), or, if the path does not exist and contains wildcards, the files and
// directories matching the pattern. Supported wildcards: * and ? within a name, [abc] / [a-z] / [!abc] character
// classes, and ** for any number of directories. Matching is case-insensitive on Windows. |ok| is set to false if the
// path does not exist, matches nothing, or could not be traversed completely.
std::vector<std::filesystem::path> CollectFiles(const std::filesystem::path& path, bool* ok);

// Remove later entries that name the same file as an earlier one (the same path spelled differently, a symlink to it,
// or another hard link), so that no file is processed twice, or twice at the same time with -p.
void RemoveDuplicateFiles(std::vector<std::filesystem::path>* files);

#endif  // FILE_COLLECTOR_H_
