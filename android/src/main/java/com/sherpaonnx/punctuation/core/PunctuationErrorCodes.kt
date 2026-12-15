package com.sherpaonnx.punctuation.core

/**
 * The punctuation codes the Kotlin bridge rejects with itself (run failures, pipelines, an init
 * that returned no result). The init and instance codes of the native side (invalid option, init
 * failed, out of memory, provider failed, instance busy, instance not found) come from the shared
 * C++ code row (punctuation/sherpa-onnx-punctuation-init.h `kPunctuationCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object PunctuationErrorCodes {
  const val INIT_FAILED = "PUNCTUATION_INIT_FAILED"
  const val PUNCTUATE_FAILED = "PUNCTUATION_FAILED"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row). A
   * live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val NOT_FOUND = "PUNCTUATION_INSTANCE_NOT_FOUND"
  const val PIPELINE_FAILED = "PUNCTUATION_PIPELINE_FAILED"
  const val OUT_OF_MEMORY = "PUNCTUATION_OUT_OF_MEMORY"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val DESTROY_FAILED = "PUNCTUATION_DESTROY_FAILED"
}
