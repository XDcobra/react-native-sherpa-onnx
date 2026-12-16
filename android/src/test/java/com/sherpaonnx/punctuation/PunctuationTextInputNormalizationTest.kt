package com.sherpaonnx.punctuation

import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization as P
import java.util.Locale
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
  fun stringAndNativeBufferCasingIgnoreTheDefaultLocale() {
    val saved = Locale.getDefault()
    try {
      for (language in listOf("tr", "az", "lt")) {
        Locale.setDefault(Locale.forLanguageTag(language))
        for ((input, expected) in listOf("ÉCOLE" to "école", "I" to "i", "É\u0000I" to "é\u0000i")) {
          assertEquals(expected, P.lowercase(input))
          assertEquals(expected, P.normalize(input, "lower", P.DEFAULT_MODE_OFFLINE))
          assertEquals(expected, P.normalize(input, null, P.DEFAULT_MODE_ONLINE))
          assertEquals(input, P.normalize(input, "none", P.DEFAULT_MODE_ONLINE))
        }
      }
    } finally {
      Locale.setDefault(saved)
    }
  }

  @Test
  fun normalizeLowercasesOnlyInLowerMode() {
    assertEquals("Grüße HELLO", P.normalize("Grüße HELLO", null, P.DEFAULT_MODE_OFFLINE))
    assertEquals("grüße hello", P.normalize("Grüße HELLO", null, P.DEFAULT_MODE_ONLINE))
    assertEquals("grüße hello", P.normalize("Grüße HELLO", "lower", P.DEFAULT_MODE_OFFLINE))
    assertEquals("Grüße HELLO", P.normalize("Grüße HELLO", "none", P.DEFAULT_MODE_ONLINE))
  }
}
