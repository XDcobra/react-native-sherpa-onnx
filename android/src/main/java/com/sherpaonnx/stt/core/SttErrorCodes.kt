package com.sherpaonnx.stt.core

/**
 * Unified STT error codes. Must match iOS and TypeScript.
 */
object SttErrorCodes {
  const val INVALID_ARGUMENT = "STT_INVALID_ARGUMENT"
  const val INSTANCE_NOT_FOUND = "STT_INSTANCE_NOT_FOUND"
  const val INIT_FAILED = "STT_INIT_FAILED"
  const val CONFIG_FAILED = "STT_CONFIG_FAILED"
  const val TRANSCRIBE_FAILED = "STT_TRANSCRIBE_FAILED"
  const val BUFFER_NOT_FOUND = "STT_BUFFER_NOT_FOUND"
  const val BUFFER_KIND_MISMATCH = "STT_BUFFER_KIND_MISMATCH"
  const val BUFFER_EMPTY = "STT_BUFFER_EMPTY"
  const val STT_OUT_OF_MEMORY = "STT_OUT_OF_MEMORY"
  const val INTERNAL_ERROR = "STT_INTERNAL_ERROR"
  const val DESTROY_FAILED = "STT_DESTROY_FAILED"

  const val STT_DEFAULT_SLICE_COUNT = 1024
  const val STT_MAX_SLICE_COUNT = 16384
}

/** The native recognizer ran out of memory (a C++ std::bad_alloc, not a Java OutOfMemoryError). */
class SttOutOfMemoryException(message: String) : RuntimeException(message)
