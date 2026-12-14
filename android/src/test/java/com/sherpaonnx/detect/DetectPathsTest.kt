package com.sherpaonnx.detect

import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

/** The native paths map reaches JS with every key, whatever the result type puts into it. */
class DetectPathsTest {

  @Test
  fun fromNative_keepsEveryKeyTheNativeSideHasPut() {
    val native = hashMapOf<String, Any?>(
      "model" to "/m/model.onnx",
      "vocab" to "/m/vocab.txt",
      "patch_embed" to "/m/patch_embed.onnx",
      "patch_embed_data" to "/m/patch_embed.onnx_data",
      "pos_embed" to "/m/pos_embed.onnx",
      "qnn_context_binary" to "/m/a.bin",
    )
    assertEquals(native.mapValues { it.value as String }, DetectPaths.fromNative(native))
  }

  @Test
  fun fromNative_dropsBlankAndNonStringValues() {
    val native = hashMapOf<Any?, Any?>("a" to "", "b" to "  ", "c" to null, "d" to 3, "e" to "/x")
    assertEquals(mapOf("e" to "/x"), DetectPaths.fromNative(native))
  }

  @Test
  fun fromNative_withoutAMapIsEmpty() {
    assertTrue(DetectPaths.fromNative(null).isEmpty())
    assertTrue(DetectPaths.fromNative("paths").isEmpty())
  }
}
