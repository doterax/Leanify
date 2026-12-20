// CLI11 converts UTF-8 with std::wstring_convert, which libc++ marks deprecated (an error with -Werror since Xcode
// 26). The warning is raised inside libc++'s own header when the member functions are instantiated, so a diagnostic
// pragma around the CLI11 include does not reach it; libc++'s switch does, and must come before any standard header.
// It only affects this file, and only libc++. (CLI11's fallback without <codecvt> is no option: it needs a UTF-8 C
// locale, which the MinGW runtime lacks, and non-ASCII arguments then abort.)
#define _LIBCPP_DISABLE_DEPRECATION_WARNINGS

#include <cctype>
#include <climits>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
// Windows.h defines min/max macros that break std::max in taskflow.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

#ifndef _WIN32
#include <unistd.h>
#endif

#include <CLI/CLI11.hpp>
#include <taskflow/taskflow.hpp>

#include "file_collector.h"
#include "fileio.h"
#include "log.h"
#include "library.h"
#include "leanify.h"
#include "options.h"
#include "utils.h"
#include "version.h"


using std::cerr;
using std::cout;
using std::endl;
using std::string;

namespace {
void SignalHandler(int sig) {
  const char* name = "Unknown signal";
  switch (sig) {
    case SIGSEGV: name = "SIGSEGV (Segmentation fault)"; break;
    case SIGABRT: name = "SIGABRT (Abort)"; break;
    case SIGFPE:  name = "SIGFPE (Floating point exception)"; break;
    case SIGILL:  name = "SIGILL (Illegal instruction)"; break;
  }
  fprintf(stderr, "\nFatal signal caught: %s (signal %d)\n", name, sig);
  fflush(stderr);
  _exit(128 + sig);
}

void InstallSignalHandlers() {
  std::signal(SIGSEGV, SignalHandler);
  std::signal(SIGABRT, SignalHandler);
  std::signal(SIGFPE,  SignalHandler);
  std::signal(SIGILL,  SignalHandler);
}

#ifdef _WIN32
LONG WINAPI CrashHandler(EXCEPTION_POINTERS* ep) {
  DWORD code = ep->ExceptionRecord->ExceptionCode;
  void* addr = ep->ExceptionRecord->ExceptionAddress;
  fprintf(stderr, "\nUnhandled exception 0x%08lX at address %p\n", code, addr);
  switch (code) {
    case EXCEPTION_ACCESS_VIOLATION:
      fprintf(stderr, "ACCESS_VIOLATION: %s address %p\n",
              ep->ExceptionRecord->ExceptionInformation[0] ? "writing" : "reading",
              reinterpret_cast<void*>(ep->ExceptionRecord->ExceptionInformation[1]));
      break;
    case EXCEPTION_STACK_OVERFLOW:
      fprintf(stderr, "STACK_OVERFLOW\n");
      break;
  }
  fflush(stderr);
  return EXCEPTION_EXECUTE_HANDLER;
}
#endif
}  // namespace

namespace {

std::atomic<int> error_count{0};

template <typename T>
std::string ToString(const T a_value, const int n = 2) {
  std::ostringstream out;
  out.precision(n);
  out << std::fixed << a_value;
  return out.str();
}

std::string BuildSize(size_t size) {
  if (size < 1024)
    return std::to_string(size) + " B";
  else if (size < 1024 * 1024)
    return ToString(size / 1024.0) + " KB";
  else
    return ToString(size / 1024.0 / 1024.0) + " MB";
}

// What the command line asks for, besides the processing Options.
struct Request {
  std::vector<std::string> paths;  // UTF-8
  std::string library_path;        // UTF-8, empty for no library
  bool quiet = false;
  // Give written files the modification time of the input.
  bool keep_mtime = false;
  // UTF-8. When set, the single input file is left unchanged and the result is written here.
  std::string output_path;
  // Extensions of the files to process / to skip (empty: no restriction).
  std::vector<std::string> include_extensions;
  std::vector<std::string> exclude_extensions;
  // Windows: pause before exiting when started outside a terminal (e.g. by dropping files on the exe).
  bool pause = false;
};

// Parses the command line into |options| and |request|. Returns an exit code when the program should stop (help,
// version, invalid arguments).
std::optional<int> ParseCommandLine(int argc, char** argv, Options* options, Request* request) {
  // Accepted for old command lines: keeping the colors of transparent pixels is now the default. It overrides
  // --lossy-transparent.
  bool png_lossless_transparent = false;
  std::string pdf_linearize = "keep";
  bool pdf_keep_embedded_files = false;

#ifdef _WIN32
  request->pause = !getenv("PROMPT");
#endif  // _WIN32

  CLI::App app{"Leanify " VERSION_STR "\nFork: https://github.com/doterax/Leanify\nBuilt with " COMPILER_STR " (" ARCH_STR ")"};
  app.get_formatter()->column_width(40);

  app.add_option("-i,--iteration", options->iterations,
                 "More iterations may produce better result, but\n"
                 "  use more time, default is 15.")
      ->check(CLI::PositiveNumber);

  app.add_option("-d,--max_depth", options->max_depth,
                 "Maximum recursive depth, default is 32.\n"
                 "  Set to 1 will disable recursive minifying.")
      ->check(CLI::PositiveNumber);

  app.add_flag("-f,--fastmode", options->fast, "Fast mode, no recompression.");
  app.add_flag("-q,--quiet", request->quiet, "No output to stdout.");
  app.add_flag("-v,--verbose", options->verbose, "Verbose output.");
  app.add_flag("-p,--parallel", options->parallel, "Distribute all tasks to all CPUs.");

  app.add_option("-o,--output", request->output_path,
                 "Write the result to this file and leave the input\n"
                 "  unchanged. Only with exactly one input file.");
  app.add_flag("--keep-mtime", request->keep_mtime, "Keep the modification time of changed files.");

  app.add_option("--ext-include", request->include_extensions,
                 "Only process files with these extensions\n"
                 "  (comma-separated, e.g. png,jpg). Files inside\n"
                 "  archives are not filtered.")
      ->allow_extra_args(false)
      ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll)
      ->delimiter(',');
  app.add_option("--ext-exclude", request->exclude_extensions,
                 "Skip files with these extensions\n"
                 "  (comma-separated, e.g. xml,jar).")
      ->allow_extra_args(false)
      ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll)
      ->delimiter(',');

  app.add_option("-l,--library", request->library_path,
                 "Use library to store and reuse already compressed files.\n"
                 "  Set * will automatically use temporary folder.");

  app.add_flag("--keep-exif", options->jpeg.keep_exif, "Do not remove Exif (JPEG APP1, PNG eXIf, WebP EXIF).");
  app.add_flag("--keep-icc", options->keep_icc_profile, "Do not remove ICC profile.");
  app.add_flag("--keep-xmp", options->keep_xmp, "Do not remove XMP metadata (JPEG, PNG, WebP).");
  app.add_flag("--keep-iptc", options->jpeg.keep_iptc, "Do not remove IPTC metadata (JPEG APP13).");

  app.add_flag("--lossy-transparent", options->lossy_transparent,
               "Allow changing the hidden colors of fully transparent\n"
               "  pixels (PNG, WebP lossless). Invisible, but it matters\n"
               "  for textures that are filtered or premultiplied.");

  // JPEG options
  app.add_flag("--jpeg-keep-all", options->jpeg.keep_all_metadata,
               "Do not remove any metadata or comments in JPEG.");
  app.add_flag("--jpeg-arithmetic", options->jpeg.force_arithmetic_coding,
               "Use arithmetic coding for JPEG.");
  app.add_option("--jpeg-lossy", options->jpeg.lossy_target,
                 "Re-encode JPEG images with jpegli when that is smaller\n"
                 "  and keeps this SSIMULACRA2 score (0-100) against the\n"
                 "  input: 90 is visually lossless, 70 high quality. Each\n"
                 "  run loses quality again. Default: 0 (off).")
      ->check(CLI::Range(0.0, 100.0));

  // PNG options
  app.add_flag("--png-lossless-transparent", png_lossless_transparent,
               "Keep the hidden colors of fully transparent pixels.\n"
               "  This is now the default; kept for old command lines.");

  app.add_option("--png-keep", options->png.keep_chunks,
                 "Do not remove these PNG chunks (comma-separated,\n"
                 "  e.g. pHYs,tEXt).")
      ->allow_extra_args(false)
      ->multi_option_policy(CLI::MultiOptionPolicy::TakeAll)
      ->delimiter(',')
      ->check([](const std::string& name) -> std::string {
        if (name.size() != 4 || !std::all_of(name.begin(), name.end(), [](char c) {
              return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
            }))
          return "PNG chunk types are 4 ASCII letters: " + name;
        return {};
      });

  // WebP options
  app.add_option("--webp-lossy", options->webp.lossy_target,
                 "Re-encode lossless WebP still images as lossy when that\n"
                 "  is smaller and keeps this SSIMULACRA2 score (0-100):\n"
                 "  90 is visually lossless, 70 high quality. Alpha stays\n"
                 "  lossless. Default: 0 (off).")
      ->check(CLI::Range(0.0, 100.0));

  // ZIP options
  app.add_flag("--zip-deflate", options->zip.force_deflate,
               "Try deflate even if not compressed originally.");

  // PDF options
  app.add_option("--pdf-linearize", pdf_linearize,
                 "PDF linearization (fast web view): keep (default)\n"
                 "  keeps linearized files linearized, never writes\n"
                 "  every file without it (smaller), always\n"
                 "  linearizes every file.")
      ->check(CLI::IsMember({ "keep", "never", "always" }));
  app.add_flag("--pdf-keep-embedded-files", pdf_keep_embedded_files,
               "Do not optimize files embedded in PDFs\n"
               "  (attachments).");

  // SVG options
  auto* svg_force_utf8 = app.add_flag("--svg-force-utf8", options->svg.force_utf8,
                                      "Convert SVG files in UTF-16, UTF-32 or\n"
                                      "  ISO-8859-1 to UTF-8 (smaller). By default\n"
                                      "  they keep their encoding.");
  app.add_flag("--svg-skip-non-utf8", options->svg.skip_non_utf8, "Leave SVG files that are not in UTF-8 unchanged.")
      ->excludes(svg_force_utf8);

  // JSON options
  app.add_option("--json-lossy", options->json_lossy_tolerance,
                 "Enable lossy JSON number optimisation with given relative tolerance.\n"
                 "  Numbers are shortened when the relative error is within the tolerance.\n"
                 "  Example: 4.9999999999999->5, 3.2333333333->3.23333 (with 1e-6).\n"
                 "  Default when omitted: 0 (lossless). Suggested value: 1e-6.");

  app.add_option("paths", request->paths, "File or directory paths to process")
      ->required();

#ifdef _WIN32
  // Take the arguments from the wide command line as UTF-8: the narrow argv is in the ANSI code page and loses every
  // character outside it, and the MinGW runtime may already have expanded wildcards in it, so its argc would not match
  // the wide command line. Patterns are expanded by CollectFiles instead.
  std::vector<std::string> utf8_args = CLI::detail::compute_win32_argv();
  std::vector<char*> utf8_argv;
  for (auto& arg : utf8_args)
    utf8_argv.push_back(arg.data());
  utf8_argv.push_back(nullptr);
  argc = static_cast<int>(utf8_args.size());
  argv = utf8_argv.data();
#endif  // _WIN32
  CLI11_PARSE(app, argc, argv);

  // Any options given -> do not pause
  if (argc > 1)
    request->pause = false;

  // The safe choice wins when both are given.
  if (png_lossless_transparent)
    options->lossy_transparent = false;
  options->pdf.linearize = pdf_linearize == "never"    ? Options::Pdf::Linearize::kNever
                           : pdf_linearize == "always" ? Options::Pdf::Linearize::kAlways
                                                       : Options::Pdf::Linearize::kKeep;
  options->pdf.process_embedded_files = !pdf_keep_embedded_files;
  // Sorted and unique, so that the cache tag does not depend on how the list was written.
  auto& chunks = options->png.keep_chunks;
  std::sort(chunks.begin(), chunks.end());
  chunks.erase(std::unique(chunks.begin(), chunks.end()), chunks.end());
  if (request->quiet)
    options->verbose = false;

  if (options->parallel && options->verbose) {
    LogError("Verbose logs not supported in parallel mode.");
    return 1;
  }
  return std::nullopt;
}

struct LeanifyResult {
  size_t new_size = 0;
  bool reused = false;  // taken from the library cache
};

// Leanifies |data| in place, taking the result from the library cache when there is one and storing it otherwise.
LeanifyResult LeanifyBuffer(std::vector<uint8_t>& data, const std::filesystem::path& file_path,
                            const std::string& filename) {
  const size_t original_size = data.size();
  // Limits how much this file may decompress in total, across all nesting levels (zip bombs).
  DecompressBudgetScope budget(original_size);
  const std::string tag = GetOptions().CacheTag(file_path);
  auto entry = Library::GetEntry(data.data(), original_size, tag.c_str());
  if (entry && entry->Exists()) {
    size_t loaded = entry->Load(data.data(), original_size);
    if (loaded)
      return { loaded, true };
    // Library load failed (race condition or corrupt cache), process normally
    return { LeanifyFile(data.data(), original_size, 0, filename), false };
  }
  size_t new_size = LeanifyFile(data.data(), original_size, 0, filename);
  if (entry)
    entry->Save(data.data(), new_size);
  return { new_size, false };
}

// The line printed for a processed file.
std::string FormatReport(const std::string& filename, size_t original_size, const LeanifyResult& result) {
  std::string log;
  if (GetOptions().parallel)
    log = "Processed: " + filename + "\n";

  const size_t new_size = result.new_size;
  if (original_size > 0 && new_size <= original_size) {
    log += BuildSize(original_size) + " -> " + BuildSize(new_size) +
           (result.reused ? "\tReused: " : "\tLeanified: ") + BuildSize(original_size - new_size) + " (" +
           ToString(100 - 100.0 * new_size / original_size) + "%)";
  } else {
    log += BuildSize(original_size) + " -> " + BuildSize(new_size);
  }
  return log;
}

// Where and how results are written.
struct WriteSettings {
  // Empty: replace the input, and only when the result is smaller. Otherwise always write the result here.
  std::filesystem::path output_path;
  bool keep_mtime = false;
};

// Writes the result for |file_path|. Returns false on error (already reported).
bool WriteResult(const std::filesystem::path& file_path, const WriteSettings& settings, const uint8_t* data,
                 size_t size) {
  std::error_code ec;
  std::optional<std::filesystem::file_time_type> mtime;
  if (settings.keep_mtime) {
    auto t = std::filesystem::last_write_time(file_path, ec);
    if (!ec)
      mtime = t;
  }

  const std::filesystem::path& target = settings.output_path.empty() ? file_path : settings.output_path;
  if (!WriteFile(target, data, size)) {
    LogError("Error writing file: ", PathToUtf8(target));
    return false;
  }

  if (mtime) {
    std::filesystem::last_write_time(target, *mtime, ec);
    if (ec) {
      LogError("Error setting modification time: ", PathToUtf8(target), ": ", ec.message());
      return false;
    }
  }
  return true;
}

// Reads, leanifies and writes back one file (when smaller, or always with an output path). Errors are reported and
// counted, never thrown.
void ProcessFile(const std::filesystem::path& file_path, const WriteSettings& settings) {
  const std::string filename = PathToUtf8(file_path);
  try {
    if (!GetOptions().parallel)
      cout << "Processing: " << filename << endl;

    auto data = ReadFile(file_path);
    if (!data) {
      error_count++;
      return;
    }
    if (data->empty())
      return;

    const size_t original_size = data->size();
    const LeanifyResult result = LeanifyBuffer(*data, file_path, filename);
    {
      std::lock_guard<std::mutex> lock(OutputMutex());
      cout << FormatReport(filename, original_size, result) << endl;
    }

    const bool write = !settings.output_path.empty() || result.new_size < original_size;
    if (write && !WriteResult(file_path, settings, data->data(), result.new_size))
      error_count++;
  } catch (const std::exception& e) {
    LogError("Error processing ", filename, ": ", e.what());
    error_count++;
  } catch (...) {
    LogError("Unknown error processing ", filename);
    error_count++;
  }
}

// Expands the command-line paths into the list of files to process, each file once.
std::vector<std::filesystem::path> CollectWorkItems(const Request& request) {
  std::vector<std::filesystem::path> work_items;
  for (const auto& path : request.paths) {
    bool path_ok = true;
    auto files = CollectFiles(PathFromUtf8(path), &path_ok);
    if (!path_ok)
      error_count++;
    work_items.insert(work_items.end(), std::make_move_iterator(files.begin()), std::make_move_iterator(files.end()));
  }
  FilterByExtension(&work_items, request.include_extensions, request.exclude_extensions);
  RemoveDuplicateFiles(&work_items);
  return work_items;
}

// Processes the files, one task each, on one thread or (with -p) on all CPUs.
void RunBatch(std::vector<std::filesystem::path> files, const WriteSettings& settings) {
  tf::Taskflow taskflow;
  for (auto& file_path : files) {
    taskflow.emplace([fp = std::move(file_path), &settings]() { ProcessFile(fp, settings); });
  }

  size_t parallel_tasks = 1;
  if (GetOptions().parallel)
    parallel_tasks = std::max(1u, std::thread::hardware_concurrency());  // 0 means unknown

  tf::Executor executor(parallel_tasks);
  executor.run(taskflow).wait();
}

void PauseIfNotTerminal(bool pause) {
// pause if Leanify is not started in terminal
// so that user can see the output instead of just a flash of a black box
#ifdef _WIN32
  if (pause)
    system("pause");
#else
  (void)pause;
#endif  // _WIN32
}

}  // namespace

int main(int argc, char** argv) {
  InstallSignalHandlers();
#ifdef _WIN32
  SetUnhandledExceptionFilter(CrashHandler);
#endif

  Options options;
  Request request;
  if (auto exit_code = ParseCommandLine(argc, argv, &options, &request))
    return *exit_code;
  SetOptions(options);

  if (request.quiet)
    cout.setstate(std::ios::failbit);
  cout << std::fixed;
  cout.precision(2);

  if (!request.library_path.empty()) {
    try {
      Library::Initialize(request.library_path);
      cout << "Library storage: " << Library::GetStorageName() << endl << endl;
    } catch (const std::runtime_error& e) {
      LogError("Error: ", e.what(), '\n');
      return 1;
    }
  }

  WriteSettings write_settings;
  write_settings.keep_mtime = request.keep_mtime;
  auto files = CollectWorkItems(request);
  if (!request.output_path.empty()) {
    if (files.size() != 1 || error_count > 0) {
      LogError("-o needs exactly one input file, got ", files.size(), ".");
      return 1;
    }
    write_settings.output_path = PathFromUtf8(request.output_path);
  }

  RunBatch(std::move(files), write_settings);

  int errors = error_count.load();
  if (errors > 0)
    cout << "Finished with " << errors << " error(s)." << endl;
  else
    cout << "Finished." << endl;

  PauseIfNotTerminal(request.pause);

  return errors > 0 ? 1 : 0;
}
