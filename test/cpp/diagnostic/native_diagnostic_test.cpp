#include "NativeDiagnostic.h"

#include <cstdio>
#include <string>

#ifdef __APPLE__
namespace sherpa::diag {
void InstallPlatformSignalHandlers() {}
void LogRecordTrail(const char*, const char*, const char*) {}
}  // namespace sherpa::diag
#endif

int main() {
  using namespace sherpa::diag;
  Record("a\"b", "x\\y", "/tmp/音声\n\t\r\x01\x1f.wav");
  for (size_t room = 0; room <= 4; ++room) {
    const std::string name = std::string(kDetailMax - 1 - room, 'a') + "🎧";
    Record("audio", "open", name.c_str());
  }
  Record("malformed", "input", "\xff\xc0\x80");
  Record("surrogate", "input", "a\xed\xa0\x80" "b\xed\xbf\xbf" "c");
  std::puts(GetSnapshotJson().c_str());
}
