package com.sherpaonnx.audio.pipeline

/**
 * The offline feature runs of the shared preflight (OfflineRunId of common/OfflineRunCodes.h, same
 * order; src/__tests__/offlineBufferCodedErrors.test.ts keeps the two in step). Every offline run
 * calls [preflight] right after its instance check, so all modules check the input the same way and
 * in the same order, and report the same code on both platforms.
 */
internal object OfflineRun {
  const val STT = 0
  const val AUDIO_TAGGING = 1
  const val LANGUAGE_ID = 2
  const val SPEAKER_EMBEDDING = 3
  const val SEPARATION = 4
  const val ENHANCEMENT = 5
  const val DIARIZATION = 6
  const val TTS = 7
  const val VAD = 8
  const val ALIGNMENT = 9

  /**
   * Checks the audio input of [runId] (`audioInBufferId`, the whole buffer or a sample range) and
   * an audio output that the run fills ([audioOutBufferId], required in memory) and an offline segment output ([segmentOutBufferId], it must exist and be
   * empty). Throws
   * [com.sherpaonnx.errors.NativeCodedException]; an empty id skips that buffer.
   */
  fun preflight(
    runId: Int,
    audioInBufferId: String,
    startSample: Int = -1,
    endSampleExclusive: Int = -1,
    audioOutBufferId: String = "",
    segmentOutBufferId: String = "",
  ) {
    AudioBufferNative.nativePreflightOfflineRun(
      runId,
      audioInBufferId,
      startSample,
      endSampleExclusive,
      audioOutBufferId,
      audioOutBufferId.isNotEmpty(),
      segmentOutBufferId,
    )
  }
}
