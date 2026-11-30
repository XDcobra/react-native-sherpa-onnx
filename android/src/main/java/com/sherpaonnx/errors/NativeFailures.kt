package com.sherpaonnx.errors

/**
 * Reads the out-of-memory flag a native result map carries. Native wrappers report a C++
 * `std::bad_alloc` as `outOfMemory = true` next to the error text (`kJniOutOfMemoryKey` in
 * `jni_native_guard.h`), so a facade can map it to its module's `<MODULE>_OUT_OF_MEMORY` code
 * instead of the generic failure code.
 */
internal object NativeFailures {
  const val OUT_OF_MEMORY_KEY = "outOfMemory"

  fun isOutOfMemory(raw: Map<*, *>?): Boolean = raw?.get(OUT_OF_MEMORY_KEY) == true

  /** Throws [NativeOutOfMemoryException] with [message] when [raw] reports a native out-of-memory. */
  fun throwIfOutOfMemory(raw: Map<*, *>?, message: String) {
    if (isOutOfMemory(raw)) throw NativeOutOfMemoryException(message)
  }
}
