// Host tests that link the audio file decoder without the platform
// diagnostics (crash trail, signal handlers): activity records are dropped.

#include "jni/diagnostic/NativeDiagnostic.h"

namespace sherpa::diag {

void Record(const char*, const char*, const char*) {}

}  // namespace sherpa::diag
