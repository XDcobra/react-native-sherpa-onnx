package com.sherpaonnx.punctuation

import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization as P
import org.junit.Assert.assertEquals
import org.junit.Test

/**
 * The Kotlin side of the punctuation input mode table. The same cases as the host test of the
 * shared C++ table (test/cpp/punctuation/punct_text_input_mode_test.cpp) that iOS uses.
 */
class PunctuationTextInputNormalizationTest {
  @Test
  fun defaultsPerEngineFamily() {
    assertEquals("none", P.DEFAULT_MODE_OFFLINE)
    assertEquals("lower", P.DEFAULT_MODE_ONLINE)
  }

  @Test
  fun knownModesPassThrough() {
    assertEquals("none", P.resolve("none", P.DEFAULT_MODE_ONLINE))
    assertEquals("lower", P.resolve("lower", P.DEFAULT_MODE_OFFLINE))
  }

  @Test
  fun unknownEmptyOrMissingFallsBackToTheDefault() {
    assertEquals("none", P.resolve(null, P.DEFAULT_MODE_OFFLINE))
    assertEquals("lower", P.resolve("", P.DEFAULT_MODE_ONLINE))
    assertEquals("lower", P.resolve("upper", P.DEFAULT_MODE_ONLINE))
    assertEquals("none", P.resolve("Lower", P.DEFAULT_MODE_OFFLINE))
  }

  @Test
  fun normalizeLowercasesOnlyInLowerMode() {
    assertEquals("Grüße HELLO", P.normalize("Grüße HELLO", null, P.DEFAULT_MODE_OFFLINE))
    assertEquals("grüße hello", P.normalize("Grüße HELLO", null, P.DEFAULT_MODE_ONLINE))
    assertEquals("grüße hello", P.normalize("Grüße HELLO", "lower", P.DEFAULT_MODE_OFFLINE))
    assertEquals("Grüße HELLO", P.normalize("Grüße HELLO", "none", P.DEFAULT_MODE_ONLINE))
  }
}
