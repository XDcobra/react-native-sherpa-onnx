package com.sherpaonnx.bridge

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.vad.core.VadOfflineResult
import com.sherpaonnx.vad.core.vadInitPayload
import org.junit.Assert.*
import org.junit.Test

class JniWritablesTest {
  private val converter = WritableConverter({ JavaOnlyMap() }, { JavaOnlyArray() })

  @Test fun packedMapValuesKeepPrecisionAndSignedRange() {
    val map = converter.soValueMap(mapOf(
      "floats" to floatArrayOf(-0.1f, 1.5f),
      "ints" to intArrayOf(Int.MIN_VALUE, Int.MAX_VALUE),
    ), "CODE")
    val floats = map.getArray("floats")!!
    assertEquals(-0.1f.toDouble(), floats.getDouble(0), 0.0)
    assertEquals(1.5, floats.getDouble(1), 0.0)
    val ints = map.getArray("ints")!!
    assertEquals(Int.MIN_VALUE, ints.getInt(0))
    assertEquals(Int.MAX_VALUE, ints.getInt(1))
  }

  @Test fun nestedPackedAndEmptyArraysKeepTheirPositions() {
    val items = listOf(floatArrayOf(), null, intArrayOf(), floatArrayOf(2f), intArrayOf(-1))
    val list = converter.soValueMap(mapOf("items" to items), "CODE").getArray("items")!!
    assertEquals(0, list.getArray(0)!!.size())
    assertTrue(list.isNull(1))
    assertEquals(0, list.getArray(2)!!.size())
    assertEquals(2.0, list.getArray(3)!!.getDouble(0), 0.0)
    assertEquals(-1, list.getArray(4)!!.getInt(0))
  }

  @Test fun soValueKeepsExplicitNullsWhileHandBuiltMapsOmitThem() {
    val raw = hashMapOf("nullable" to null, "switches" to arrayListOf(hashMapOf("from" to null, "to" to "en")))
    val result = converter.soValueMap(raw, "CODE")
    assertTrue(result.hasKey("nullable"))
    assertTrue(result.isNull("nullable"))
    val row = result.getArray("switches")!!.getMap(0)!!
    assertTrue(row.hasKey("from"))
    assertTrue(row.isNull("from"))
    val legacy = converter.map(raw, "CODE")
    assertFalse(legacy.hasKey("nullable"))
    assertFalse(legacy.getArray("switches")!!.getMap(0)!!.hasKey("from"))
  }

  @Test fun computeControlFieldsStayOffTheWire() {
    val tags = hashMapOf<String, Any>("success" to true, "events" to emptyList<Any>())
    val result = converter.soValueMap(computePayload(tags), "CODE")
    assertFalse(result.hasKey("success"))
    assertEquals(0, result.getArray("events")!!.size())
    val identified = hashMapOf<String, Any>("success" to true, "lang" to "en")
    val language = converter.soValueMap(computePayload(identified), "CODE")
    assertFalse(language.hasKey("success"))
    assertEquals("en", language.getString("lang"))
  }

  @Test fun vadConsumesPrivateFieldsAndPreservesStats() {
    val init = hashMapOf<String, Any>("success" to true, "executionProvider" to "cpu")
    val info = converter.soValueMap(vadInitPayload(init), "CODE")
    assertFalse(info.hasKey("success"))
    assertEquals("cpu", info.getString("executionProvider"))
    val segments = arrayListOf(hashMapOf("startSample" to 0, "endSample" to 800))
    val result = VadOfflineResult(hashMapOf(
      "sampleRate" to 16000, "segments" to segments, "segmentCount" to 1, "speechDurationUs" to 50000.0,
    ))
    assertEquals(16000, result.sampleRate)
    assertSame(segments, result.segments)
    val stats = converter.soValueMap(result.stats, "CODE")
    assertFalse(stats.hasKey("sampleRate"))
    assertFalse(stats.hasKey("segments"))
    assertEquals(1, stats.getInt("segmentCount"))
    assertEquals(50000.0, stats.getDouble("speechDurationUs"), 0.0)
  }

  @Test fun soValueInitKeepsPublicSuccess() {
    val init = hashMapOf("success" to true, "executionProvider" to "cpu")
    assertTrue(converter.soValueMap(init, "CODE").getBoolean("success"))
  }

  @Test fun computeFailuresReject() {
    assertThrows(IllegalStateException::class.java) { computePayload(hashMapOf()) }
    val failed = hashMapOf<String, Any>("success" to false, "errorCode" to "TAG_FAILED", "error" to "failed")
    val error = assertThrows(NativeCodedException::class.java) { computePayload(HashMap(failed)) }
    assertEquals("TAG_FAILED", error.code)
    failed["outOfMemory"] = true
    assertThrows(NativeOutOfMemoryException::class.java) { computePayload(failed) }
    assertThrows(IllegalStateException::class.java) { computePayload(null) }
  }

  @Test fun unsupportedContentsStillFailWithModuleCode() {
    val error = assertThrows(NativeCodedException::class.java) {
      converter.map(mapOf("rows" to listOf(byteArrayOf(1))), "CODE")
    }
    assertEquals("CODE", error.code)
  }
}
