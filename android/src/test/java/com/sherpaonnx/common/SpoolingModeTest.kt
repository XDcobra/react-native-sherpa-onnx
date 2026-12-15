package com.sherpaonnx.common

import org.junit.Assert.assertEquals
import org.junit.Test

class SpoolingModeTest {
  @Test
  fun nativeValuesAndFallbackMatchTextAndSegmentBuffers() {
    assertEquals("off", SpoolingMode.fromNative(0).rawValue())
    assertEquals("auto", SpoolingMode.fromNative(1).rawValue())
    assertEquals("on", SpoolingMode.fromNative(2).rawValue())
    assertEquals(SpoolingMode.ON, SpoolingMode.fromNative(-1))
    assertEquals(SpoolingMode.ON, SpoolingMode.fromNative(3))
  }
}
