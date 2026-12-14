package com.sherpaonnx.errors

/**
 * Stand-in for the shared C++ reader (`sherpaonnx::ProviderFailureProvider`, JNI), which a JVM unit
 * test cannot load: the last `(execution provider <p>)` of the text, `unknown` without one. The
 * real reader has its own host test (native_run_exception_test).
 */
object FakeProviderReader {
  private const val MARKER = "(execution provider "

  /** Mirrors the C++ reader: last marker, up to its closing paren; unclosed or empty is unknown. */
  fun read(text: String): String {
    val begin = text.lastIndexOf(MARKER)
    if (begin < 0) return ProviderErrors.UNKNOWN_PROVIDER
    val from = begin + MARKER.length
    val end = text.indexOf(')', from)
    return if (end <= from) ProviderErrors.UNKNOWN_PROVIDER else text.substring(from, end)
  }

  fun install() {
    ProviderErrors.providerReader = ::read
  }
}
