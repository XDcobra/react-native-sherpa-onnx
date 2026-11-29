package com.sherpaonnx.errors

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** How a run failure reaches a pipeline completion and a rejection code. */
class ProviderErrorsTest {

  @Test
  fun completionError_putsTheProviderCodeFirst() {
    val e = ProviderErrors.ProviderFailedException(
      "PUNCTUATION_PROVIDER_FAILED",
      "AddPunct failed (execution provider coreml)",
      "coreml",
    )
    assertEquals(
      "PUNCTUATION_PROVIDER_FAILED: AddPunct failed (execution provider coreml)",
      ProviderErrors.completionError(e, "fallback"),
    )
  }

  @Test
  fun completionError_keepsANativeMessageThatNamesItsCode() {
    val native = RuntimeException("KWS_PROVIDER_FAILED: Decode failed (execution provider xnnpack)")
    assertEquals(native.message, ProviderErrors.completionError(native, "fallback"))
    // Wrapped once more by a worker.
    assertEquals(
      native.message,
      ProviderErrors.completionError(IllegalStateException("outer", native), "fallback"),
    )
  }

  @Test
  fun completionError_leavesOtherErrorsAsTheyAre() {
    assertEquals(
      "Failed to commit text segment",
      ProviderErrors.completionError(IllegalStateException("Failed to commit text segment"), "x"),
    )
    assertEquals("fallback", ProviderErrors.completionError(IllegalStateException(), "fallback"))
  }

  @Test
  fun fromNativeMessage_onlyForAProviderCodeAtTheStart() {
    val parsed = ProviderErrors.fromNativeMessage(
      "STT_PROVIDER_FAILED: Decode failed (execution provider nnapi)",
    )
    assertEquals("STT_PROVIDER_FAILED", parsed?.code)
    assertEquals("nnapi", parsed?.provider)
    assertNull(ProviderErrors.fromNativeMessage("STT not initialized. Call initialize() first."))
    assertNull(ProviderErrors.fromNativeMessage("Decode failed: STT_PROVIDER_FAILED: x"))
  }
}
