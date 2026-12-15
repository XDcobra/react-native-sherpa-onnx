package com.sherpaonnx.vad.core

/**
 * The VAD codes the Kotlin bridge rejects with itself (buffers, pipelines, run failures). The init
 * and instance codes (invalid argument, init failed, out of memory at init, provider, busy, not
 * found) come from the shared C++ code row (vad/sherpa-onnx-vad-init.h `kVadCodes`).
 */
object VadErrorCodes {
  const val BUFFER_NOT_FOUND = "VAD_BUFFER_NOT_FOUND"
  const val BUFFER_KIND_MISMATCH = "VAD_BUFFER_KIND_MISMATCH"
  const val PIPELINE_NOT_FOUND = "VAD_PIPELINE_NOT_FOUND"
  const val PIPELINE_ALREADY_RUNNING = "VAD_PIPELINE_ALREADY_RUNNING"
  const val INSTANCE_NOT_FOUND = "VAD_INSTANCE_NOT_FOUND"
  const val INTERNAL_ERROR = "VAD_INTERNAL_ERROR"
  const val OUT_OF_MEMORY = "VAD_OUT_OF_MEMORY"
}
