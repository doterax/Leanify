#ifndef LOG_H_
#define LOG_H_

#include <iostream>
#include <mutex>
#include <sstream>
#include <string>

#include "options.h"

// Output for the user. Files are processed in parallel, so every call builds its whole line first and writes it under
// one lock: lines from different workers never interleave. The line uses the target stream's formatting (main sets
// fixed notation with 2 decimals on stdout), and -q silences stdout as before.

// Held while writing a line to stdout or stderr.
std::mutex& OutputMutex();

namespace log_detail {

template <typename... Parts>
void WriteLine(std::ostream& stream, const Parts&... parts) {
  std::ostringstream line;
  line.copyfmt(stream);
  (line << ... << parts);
  std::lock_guard<std::mutex> lock(OutputMutex());
  stream << line.str() << std::endl;
}

}  // namespace log_detail

// An error or warning, on stderr.
template <typename... Parts>
void LogError(const Parts&... parts) {
  log_detail::WriteLine(std::cerr, parts...);
}

// A notice on stdout.
template <typename... Parts>
void LogInfo(const Parts&... parts) {
  log_detail::WriteLine(std::cout, parts...);
}

// Details on stdout, only with -v.
template <typename... Parts>
void VerbosePrint(const Parts&... parts) {
  if (GetOptions().verbose)
    log_detail::WriteLine(std::cout, parts...);
}

// Prints the name of an embedded file, indented by nesting depth ("-> -> name").
void PrintFileName(const std::string& name, int depth);

#endif  // LOG_H_
