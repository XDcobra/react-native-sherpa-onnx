package com.sherpaonnx.stt

import com.facebook.react.bridge.JavaOnlyArray
import com.facebook.react.bridge.JavaOnlyMap
import com.sherpaonnx.bridge.UnsupportedOptionValue
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.stt.core.typedModelOptionsBlock
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class SttModelOptionsWireTest {
  @Test
  fun numbersStayDoublesAndKeepLargeValues() {
    val block = typedModelOptionsBlock(
      JavaOnlyMap.of("seed", 123456789.0, "maxNewTokens", 1.2345678e7, "temperature", 0.5),
    )!!
    assertEquals(123456789.0, block["seed"])
    assertEquals(1.2345678e7, block["maxNewTokens"])
    assertEquals(0.5, block["temperature"])
    assertTrue(block["seed"] is Double)
    // Double.toString of 1.2345678E7 is "1.2345678E7": it must not be what crosses.
    assertTrue(block.values.none { it is String })
  }

  @Test
  fun stringsAndBooleansKeepTheirTypes() {
    val block = typedModelOptionsBlock(
      JavaOnlyMap.of("language", "de", "enableItn", true, "enablePunctuation", false),
    )!!
    assertEquals("de", block["language"])
    assertEquals(true, block["enableItn"])
    assertEquals(false, block["enablePunctuation"])
  }

  @Test
  fun nullValuesAreSkipped() {
    val map = JavaOnlyMap()
    map.putNull("language")
    map.putDouble("seed", 7.0)
    val block = typedModelOptionsBlock(map)!!
    assertEquals(setOf("seed"), block.keys)
  }

  @Test
  fun emptyAndAbsentBlocksAreTheSame() {
    assertNull(typedModelOptionsBlock(null))
    assertNull(typedModelOptionsBlock(JavaOnlyMap()))
    val onlyNull = JavaOnlyMap()
    onlyNull.putNull("language")
    assertNull(typedModelOptionsBlock(onlyNull))
  }

  @Test
  fun arraysAndMapsAreForwardedAsUnsupportedNotDropped() {
    val map = JavaOnlyMap.of(
      "seed", 7.0,
      "hotwords", JavaOnlyArray.of("a", "b"),
      "nested", JavaOnlyMap.of("x", 1.0),
    )
    val block = typedModelOptionsBlock(map)!!
    assertEquals(7.0, block["seed"])
    assertTrue(block["hotwords"] === UnsupportedOptionValue)
    assertTrue(block["nested"] === UnsupportedOptionValue)
    // A block that holds only such a value is not empty: the native parse must see and reject it.
    val only = typedModelOptionsBlock(JavaOnlyMap.of("language", JavaOnlyArray.of("de")))
    assertEquals(setOf("language"), only!!.keys)
  }

  @Test
  fun typedOptionMapForwardsEveryScalarGenericallyAndSkipsTheNamedKeys() {
    val map = JavaOnlyMap.of(
      "anyFutureKey", 3.0,
      "flag", true,
      "name", "x",
      "modelPaths", JavaOnlyMap.of("encoder", "/e"),
      "modelDir", "/m",
    )
    val out = typedOptionMap(map, setOf("modelPaths", "modelDir"))
    assertEquals(setOf("anyFutureKey", "flag", "name"), out.keys)
    assertEquals(3.0, out["anyFutureKey"])
    assertTrue(typedOptionMap(null).isEmpty())
  }
}
