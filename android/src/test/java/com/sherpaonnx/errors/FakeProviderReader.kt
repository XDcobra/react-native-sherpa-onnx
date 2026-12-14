package com.sherpaonnx.errors

/**
 * Stand-in for the shared C++ reader (`sherpaonnx::ProviderFailureProvider`, JNI), which a JVM unit
 * test cannot load: the last `(execution provider <p>)` of the text, `unknown` without one. The
 * real reader has its own host test (native_run_exception_test).
 */
object FakeProviderReader {
  private val marker = Regex("\\(execution provider ([^)]+)\\)")

  fun install() {
    ProviderErrors.providerReader = { text ->
      marker.findAll(text).lastOrNull()?.groupValues?.get(1) ?: ProviderErrors.UNKNOWN_PROVIDER
    }
  }
}
