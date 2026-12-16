package com.sherpaonnx.audio.pipeline

/**
 * Unified error codes for the pipeline audio buffer subsystem.
 * Bridge-only codes.
 */
object PipelineAudioErrorCodes {
  const val BUFFER_NOT_FOUND = "AUDIO_BUFFER_NOT_FOUND"
  const val INVALID_ARGUMENT = "AUDIO_INVALID_ARGUMENT"
  const val INVALID_STATE = "AUDIO_INVALID_STATE"
  const val FILE_WRITE_FAILED = "AUDIO_FILE_WRITE_FAILED"
  const val CAPTURE_FAILED = "AUDIO_CAPTURE_FAILED"
  const val BUFFER_NOT_RECORDING = "AUDIO_BUFFER_NOT_RECORDING"
  const val TRANSFER_SPOOL_UNAVAILABLE = "AUDIO_TRANSFER_SPOOL_UNAVAILABLE"
  const val BUFFER_INVALIDATED = "AUDIO_BUFFER_INVALIDATED"
  const val BUFFER_SOURCE_MODIFIED = "AUDIO_BUFFER_SOURCE_MODIFIED"
  const val INTERNAL_ERROR = "AUDIO_INTERNAL_ERROR"
}
