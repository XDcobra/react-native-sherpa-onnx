package com.sherpaonnx.segment.pipeline

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import org.json.JSONObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class JsonToReactUtilsTest {
  @Test
  fun segmentPayloadKeepsNestedArraysAndExplicitNulls() {
    val entry = OfflineSegmentEntry.segmentsFromJson(
      """{"segments":[{"payload":{"labels":["speech",null,{"score":null}],"extra":null}}]}""",
    ).single()
    val converter = JsonToReactConverter({ JavaOnlyMap() }, { JavaOnlyArray() })
    val payload = converter.jsonObjectToWritableMap(JSONObject(checkNotNull(entry.payloadJson)))
    val labels = checkNotNull(payload.getArray("labels"))

    assertEquals("speech", labels.getString(0))
    assertTrue(labels.isNull(1))
    assertTrue(checkNotNull(labels.getMap(2)).isNull("score"))
    assertTrue(payload.hasKey("extra"))
    assertTrue(payload.isNull("extra"))
  }
}
