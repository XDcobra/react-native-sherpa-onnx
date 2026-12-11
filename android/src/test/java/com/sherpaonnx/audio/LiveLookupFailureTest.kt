package com.sherpaonnx.audio

import com.sherpaonnx.audio.pipeline.LiveLookupFailure
import org.junit.Assert.assertEquals
import org.junit.Test

/** What a live pipeline starter reports when its live audio buffer id does not resolve. */
class LiveLookupFailureTest {
  @Test
  fun aMovedLiveIdAnswersInvalidatedNotNotFound() {
    val failure =
      LiveLookupFailure.resolve(true, "live_7", "Input live audio buffer", "KWS_PIPELINE_AUDIO_BUFFER_NOT_FOUND")
    assertEquals("AUDIO_BUFFER_INVALIDATED", failure.code)
    assertEquals(
      "Input live audio buffer live_7 was moved into an offline buffer and is no longer valid",
      failure.message,
    )
  }

  @Test
  fun anUnknownIdKeepsTheModulesNotFoundCode() {
    val failure =
      LiveLookupFailure.resolve(false, "live_9", "Input live audio buffer", "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND")
    assertEquals("STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND", failure.code)
    assertEquals("Input live audio buffer not found: live_9", failure.message)
  }
}
