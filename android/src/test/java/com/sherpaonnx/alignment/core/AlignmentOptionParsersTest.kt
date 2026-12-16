package com.sherpaonnx.alignment.core

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class AlignmentOptionParsersTest {
  @Test
  fun sampleCountsPassRawNumbersAndReplaceNonNumbers() {
    val options = JavaOnlyMap.of(
      "segmentSampleCounts", "not an array",
      "chunks", JavaOnlyMap.of(
        "segmentSampleCounts", JavaOnlyArray.of(3e9, -4.5, null, "5", 0.5),
        "sampleRate", 16000.0,
      ),
    )
    val counts = checkNotNull(AlignmentOptionParsers.segmentSampleCounts(options))
    assertArrayEquals(doubleArrayOf(3e9, -4.5, Double.NaN, Double.NaN, 0.5), counts, 0.0)
    assertEquals(16000.0, AlignmentOptionParsers.estimatedSampleRate(options, 8000), 0.0)
    assertNull(AlignmentOptionParsers.segmentSampleCounts(JavaOnlyMap()))
  }

  @Test
  fun pcmSliceKeepsBoundsForNativeValidation() {
    val descriptor = AlignmentOptionParsers.pcmSliceDescriptor(
      JavaOnlyMap.of("audioBufferId", " off_audio ", "startSample", 2147483648.0),
    )
    assertEquals("off_audio", descriptor.audioBufferId)
    assertEquals(2147483648.0, descriptor.startSample, 0.0)
    assertTrue(descriptor.sampleCount.isNaN())
  }
}
