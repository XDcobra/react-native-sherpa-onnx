package com.sherpaonnx.stt.core

/**
 * The STT codes the Kotlin bridge rejects with itself (buffers, pipelines, run failures, a content
 * URI that cannot be resolved). The init and instance codes of the native side (invalid option,
 * init failed, out of memory, provider failed, instance busy, instance not found) come from the
 * shared C++ code row (stt/sherpa-onnx-stt-codes.h `kSttCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object SttErrorCodes {
  /** A pipeline start argument (the chunk size) and a blank-id check of a Kotlin-only call. */
  const val INVALID_ARGUMENT = "STT_INVALID_ARGUMENT"
  /** A content URI of an init option that cannot be resolved to a file (Kotlin only). */
  const val INIT_FAILED = "STT_INIT_FAILED"
  const val CONFIG_FAILED = "STT_CONFIG_FAILED"
  const val TRANSCRIBE_FAILED = "STT_TRANSCRIBE_FAILED"
  const val BUFFER_NOT_FOUND = "STT_BUFFER_NOT_FOUND"
  const val STT_OUT_OF_MEMORY = "STT_OUT_OF_MEMORY"
  const val INTERNAL_ERROR = "STT_INTERNAL_ERROR"
  const val DESTROY_FAILED = "STT_DESTROY_FAILED"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row).
   * A live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "STT_INSTANCE_NOT_FOUND"

  const val STT_DEFAULT_SLICE_COUNT = 1024
  const val STT_MAX_SLICE_COUNT = 16384
}

/** The native recognizer ran out of memory (a C++ std::bad_alloc, not a Java OutOfMemoryError). */
class SttOutOfMemoryException(message: String) : RuntimeException(message)
