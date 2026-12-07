package com.sherpaonnx.errors

/**
 * Reads the out-of-memory flag a native result map carries. Native wrappers report a C++
 * `std::bad_alloc` as `outOfMemory = true` next to the error text (`kJniOutOfMemoryKey` in
 * `jni_native_guard.h`), so a facade can map it to its module's `<MODULE>_OUT_OF_MEMORY` code
 * instead of the generic failure code.
 */
internal object NativeFailures {
  const val OUT_OF_MEMORY_KEY = "outOfMemory"

  private val ALLOCATION_FAILURE_TEXTS =
    listOf("bad_alloc", "bad allocation", "failed to allocate memory")

  /**
   * True when an exception text reports a failed PROCESS allocation (case-insensitive). Mirrors
   * `IsAllocationFailureText` in `ort/NativeRunGuard.h`, so Kotlin and C++ agree on what
   * ONNX Runtime and libc++ emit. An accelerator's own "out of memory" (device memory) is not
   * matched: that is a provider failure, not `<MODULE>_OUT_OF_MEMORY`.
   */
  fun isAllocationFailureText(text: String?): Boolean =
    text != null && ALLOCATION_FAILURE_TEXTS.any { text.contains(it, ignoreCase = true) }

  fun isOutOfMemory(raw: Map<*, *>?): Boolean = raw?.get(OUT_OF_MEMORY_KEY) == true

  /** Throws [NativeOutOfMemoryException] with [message] when [raw] reports a native out-of-memory. */
  fun throwIfOutOfMemory(raw: Map<*, *>?, message: String) {
    if (isOutOfMemory(raw)) throw NativeOutOfMemoryException(message)
  }
}
