package com.sherpaonnx.detect

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

/** The "auto" sentinel is read like the native `IsAutoModelType`: empty or "auto", trimmed, any case. */
class ModelTypeInputTest {

  @Test
  fun sentinelSpellings_areAuto() {
    for (raw in listOf(null, "", "  ", "auto", "Auto", "AUTO", " auto\n", "\tAuTo ")) {
      assertTrue("'$raw'", isAutoModelType(raw))
    }
  }

  @Test
  fun concreteTypes_areNotAuto() {
    for (raw in listOf("whisper", "ct_transformer", "autoX", "my auto", "silero_vad")) {
      assertFalse("'$raw'", isAutoModelType(raw))
    }
  }
}
