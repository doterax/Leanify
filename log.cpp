#include "log.h"

std::mutex& OutputMutex() {
  static std::mutex mutex;
  return mutex;
}

void PrintFileName(const std::string& name, int depth) {
  std::string line;
  for (int i = 1; i < depth; i++)
    line += "-> ";
  line += name;
  LogInfo(line);
}
