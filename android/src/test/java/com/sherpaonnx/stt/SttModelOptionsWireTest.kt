package com.sherpaonnx.stt

import com.facebook.react.bridge.JavaOnlyMap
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
}
