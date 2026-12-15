package com.sherpaonnx.diarization.core

/**
 * The diarization codes the Kotlin bridge rejects with itself (buffers, pipelines, run failures).
 * The init and instance codes of the native side (invalid option, init failed, out of memory,
 * provider failed, instance busy, instance not found) come from the shared C++ code row. Must
 * match iOS and TypeScript.
 */
object DiarizationErrorCodes {
  const val TAG = "SherpaOnnxDiarization"

  const val DIARIZATION_DETECT_FAILED = "DIARIZATION_DETECT_FAILED"
  const val DIARIZATION_INIT_FAILED = "DIARIZATION_INIT_FAILED"
  const val DIARIZATION_FAILED = "DIARIZATION_FAILED"
  const val DIARIZATION_DESTROY_FAILED = "DIARIZATION_DESTROY_FAILED"
  const val DIARIZATION_BUFFER_NOT_FOUND = "DIARIZATION_BUFFER_NOT_FOUND"
  const val DIARIZATION_BUFFER_KIND_MISMATCH = "DIARIZATION_BUFFER_KIND_MISMATCH"
  const val DIARIZATION_CANCELLED = "DIARIZATION_CANCELLED"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row,
   * diarization/sherpa-onnx-diarization-offline-init.h `kDiarizationCodes`). A streaming worker that
   * gets it from a native call ends quietly: its engine was destroyed or re-initialized under it, and
   * the pipeline is being stopped.
   */
  const val DIARIZATION_INSTANCE_NOT_FOUND = "DIARIZATION_INSTANCE_NOT_FOUND"
  const val DIARIZATION_OUT_OF_MEMORY = "DIARIZATION_OUT_OF_MEMORY"
}
