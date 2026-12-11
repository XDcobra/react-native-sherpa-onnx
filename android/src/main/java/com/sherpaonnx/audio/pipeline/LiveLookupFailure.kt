package com.sherpaonnx.audio.pipeline

/**
 * Error a live pipeline starter reports when its live audio buffer id is not registered: an id that
 * was moved into an offline buffer answers `AUDIO_BUFFER_INVALIDATED`, any other unknown id keeps the
 * module's own not-found code.
 */
data class LiveLookupFailure(val code: String, val message: String) {
  companion object {
    /** [label] names the buffer role, e.g. "Input live audio buffer". */
    fun resolve(
      invalidated: Boolean,
      bufferId: String,
      label: String,
      notFoundCode: String,
    ): LiveLookupFailure =
      if (invalidated) {
        LiveLookupFailure(
          PipelineAudioErrorCodes.BUFFER_INVALIDATED,
          "$label $bufferId was moved into an offline buffer and is no longer valid",
        )
      } else {
        LiveLookupFailure(notFoundCode, "$label not found: $bufferId")
      }
  }
}
