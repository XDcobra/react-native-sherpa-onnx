package com.sherpaonnx.tts.config

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNotNull
import org.junit.Assert.assertNull
import org.junit.Assert.assertTrue
import org.junit.Test

class TtsInitOptionsParserLexiconTest {
  @Test
  fun severalLexiconsOnlyForMatchaKokoroKittenZipvoice() {
    for (type in listOf("matcha", "kokoro", "kitten", "zipvoice")) {
      assertTrue(type, TtsInitOptionsParser.acceptsSeveralLexicons(type))
      assertNull(type, TtsInitOptionsParser.explicitLexiconError(type, "/a.txt,/b.txt"))
    }
    assertFalse(TtsInitOptionsParser.acceptsSeveralLexicons("vits"))
  }

  @Test
  fun vitsTakesOneLexicon() {
    assertNull(TtsInitOptionsParser.explicitLexiconError("vits", "/a.txt"))
    assertNotNull(TtsInitOptionsParser.explicitLexiconError("vits", "/a.txt,/b.txt"))
  }

  @Test
  fun pocketAndSupertonicHaveNoLexicon() {
    assertNotNull(TtsInitOptionsParser.explicitLexiconError("pocket", "/a.txt"))
    assertNotNull(TtsInitOptionsParser.explicitLexiconError("supertonic", "/a.txt"))
  }

  @Test
  fun noExplicitLexiconIsNeverAnError() {
    assertNull(TtsInitOptionsParser.explicitLexiconError("pocket", null))
    assertNull(TtsInitOptionsParser.explicitLexiconError("pocket", " "))
  }

  @Test
  fun detectedLexiconsKeepTheirOrderAndPickById() {
    val detected = arrayListOf<Any>(
      hashMapOf("id" to "default", "path" to "/m/lexicon.txt"),
      hashMapOf("id" to "en-us", "path" to "/m/lexicon-en-us.txt"),
    )
    assertEquals("/m/lexicon.txt,/m/lexicon-en-us.txt", TtsInitOptionsParser.joinAllLexiconPathsFromDetect(detected))
    assertEquals("/m/lexicon-en-us.txt", TtsInitOptionsParser.resolveLexiconPathFromDetect(detected, "en-us"))
    assertEquals("/m/lexicon.txt", TtsInitOptionsParser.resolveLexiconPathFromDetect(detected, null))
    assertNull(TtsInitOptionsParser.resolveLexiconPathFromDetect(detected, "xx"))
  }
}
