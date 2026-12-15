package com.sherpaonnx.kws.core

/**
 * The KWS codes the Kotlin bridge rejects with itself (pipelines, run failures). The init and
 * instance codes of the native side (invalid option, init failed, out of memory, provider failed,
 * instance busy, instance not found) come from the shared C++ code row
 * (kws/sherpa-onnx-kws-init.h `kKwsCodes`). Bridge-only codes: the init and instance codes come from that C++ row.
 */
object KwsErrorCodes {
  const val INTERNAL_ERROR = "KWS_INTERNAL_ERROR"
  const val DESTROY_FAILED = "KWS_DESTROY_FAILED"
  const val INIT_FAILED = "KWS_INIT_FAILED"
  const val INVALID_ARGUMENT = "KWS_INVALID_ARGUMENT"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row). A
   * streaming worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "KWS_INSTANCE_NOT_FOUND"
  const val OUT_OF_MEMORY = "KWS_OUT_OF_MEMORY"
}
