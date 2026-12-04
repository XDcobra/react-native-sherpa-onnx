package com.sherpaonnx.text.pipeline

import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class LiveTextSegmentStartTimeTest {

  @Test
  fun parseSegmentsJson_readsStartTimeUs() {
    val json =
      """[{"text":"hello","source":"stt_stream","segmentIndex":0,"metaJson":"","tokens":["hel","lo"],"timestampsUs":[0,300000],"startTimeUs":12340000}]"""
    val segments = LiveTextEntry.parseSegmentsJson(json)
    assertEquals(1, segments.size)
    assertEquals(12340000L, segments[0].startTimeUs)
    assertArrayEquals(longArrayOf(0L, 300000L), segments[0].timestampsUs)
  }

  @Test
  fun parseSegmentsJson_missingStartTimeIsNull() {
    val json =
      """[{"text":"manual","source":"append","segmentIndex":0,"metaJson":"","tokens":[],"timestampsUs":[]}]"""
    val segments = LiveTextEntry.parseSegmentsJson(json)
    assertNull(segments[0].startTimeUs)
  }

  @Test
  fun parseSegmentsJson_zeroStartTimeIsKept() {
    val json =
      """[{"text":"first","source":"stt_stream","segmentIndex":0,"metaJson":"","tokens":["a"],"timestampsUs":[0],"startTimeUs":0}]"""
    assertEquals(0L, LiveTextEntry.parseSegmentsJson(json)[0].startTimeUs)
  }
}
