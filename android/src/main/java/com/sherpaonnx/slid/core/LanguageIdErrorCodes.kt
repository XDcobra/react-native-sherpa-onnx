package com.sherpaonnx.slid.core

/**
 * The language identification codes the Kotlin bridge rejects with itself (buffers, pipelines, run
 * failures). The init and instance codes of the native side (invalid option, init failed, out of
 * memory, provider failed, instance busy, instance not found) come from the shared C++ code row
 * (slid/sherpa-onnx-language-id-init.h `kLanguageIdCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object LanguageIdErrorCodes {
  const val TAG = "SherpaOnnxLanguageId"

  const val INIT_FAILED = "LANGUAGE_ID_INIT_FAILED"
  const val IDENTIFY_FAILED = "LANGUAGE_ID_IDENTIFY_FAILED"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row). A
   * live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "LANGUAGE_ID_INSTANCE_NOT_FOUND"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val DESTROY_FAILED = "LANGUAGE_ID_DESTROY_FAILED"
  const val BUFFER_NOT_FOUND = "LANGUAGE_ID_BUFFER_NOT_FOUND"
  const val INVALID_ARGUMENT = "LANGUAGE_ID_INVALID_ARGUMENT"
  const val LANGUAGE_ID_OUT_OF_MEMORY = "LANGUAGE_ID_OUT_OF_MEMORY"
}
