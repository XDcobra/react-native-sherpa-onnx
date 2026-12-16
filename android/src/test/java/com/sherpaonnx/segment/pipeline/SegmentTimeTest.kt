package com.sherpaonnx.segment.pipeline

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
      assertEquals(
        row.toString(), row.getLong("expectedUs"),
        SegmentRecord.framesToUs(row.getLong("frames"), row.getInt("sampleRate")),
      )
    }
  }
}
