package com.sherpaonnx.segment.pipeline

import com.sherpaonnx.audio.TimeConv
import org.json.JSONArray
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class SegmentTimeTest {
  @Test
  fun sharedFramesToUsFixture() {
    val fixture = checkNotNull(javaClass.getResourceAsStream("/audiobuffer/frames-to-us.json"))
    val cases = JSONArray(fixture.bufferedReader().use { it.readText() })
    assertTrue(cases.length() > 0)
    for (index in 0 until cases.length()) {
      val row = cases.getJSONObject(index)
      val rate = row.getInt("sampleRate")
      val us = row.getLong("expectedUs")
      assertEquals(
        row.toString(), us, SegmentRecord.framesToUs(row.getLong("frames"), rate),
      )
      assertEquals(row.toString(), row.getLong("expectedFrame"), TimeConv.usToFrames(us.toDouble(), rate))
    }
  }

  @Test
  fun roundTripsAllFramesInASecondAtCommonRates() {
    for (rate in intArrayOf(8000, 16000, 22050, 44100, 48000)) {
      for (frame in 0L..rate.toLong()) {
        val us = SegmentRecord.framesToUs(frame, rate)
        assertEquals("$rate Hz", frame, TimeConv.usToFrames(us.toDouble(), rate))
      }
    }
    assertEquals(3L, TimeConv.usToFrames(3_000_000.0 / 44100, 44100))
    assertEquals(1L, TimeConv.usToFrames(62.50000000001, 16000))
  }
}
