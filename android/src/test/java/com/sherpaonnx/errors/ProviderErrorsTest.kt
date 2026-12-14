package com.sherpaonnx.errors

import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

/** How a run failure reaches a pipeline completion and a rejection code. */
class ProviderErrorsTest {
  init {
    FakeProviderReader.install()
  }

  @Test
  fun aBareSuffixIsNotAProviderFailedCode() {
    assertEquals(false, ProviderErrors.isProviderFailedCode("_PROVIDER_FAILED"))
    assertEquals(true, ProviderErrors.isProviderFailedCode("STT_PROVIDER_FAILED"))
    assertEquals("unknown", ProviderErrors.providerOfMessage(null))
  }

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
  fun completionError_namesTheCodeOfACodedNativeProviderFailure() {
    val native = NativeCodedException(
      "KWS_PROVIDER_FAILED",
      "KWS_PROVIDER_FAILED: Decode failed (execution provider xnnpack)",
    )
    assertEquals(native.message, ProviderErrors.completionError(native, "fallback"))
    // Wrapped once more by a worker.
    assertEquals(
      native.message,
      ProviderErrors.completionError(IllegalStateException("outer", native), "fallback"),
    )
    val bare = NativeCodedException("KWS_PROVIDER_FAILED", "Decode failed (execution provider xnnpack)")
    assertEquals(
      "KWS_PROVIDER_FAILED: Decode failed (execution provider xnnpack)",
      ProviderErrors.completionError(bare, "fallback"),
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
  fun providerFailureOf_readsTheCodeNeverTheText() {
    val coded = ProviderErrors.providerFailureOf(
      NativeCodedException("STT_PROVIDER_FAILED", "Decode failed (execution provider nnapi)"),
    )
    assertEquals("STT_PROVIDER_FAILED", coded?.code)
    assertEquals("nnapi", coded?.provider)
    assertNull(ProviderErrors.providerFailureOf(NativeCodedException("STT_TRANSCRIBE_FAILED", "x")))
    // Text that looks like a provider failure is not one: only the code counts.
    assertNull(
      ProviderErrors.providerFailureOf(
        RuntimeException("STT_PROVIDER_FAILED: Decode failed (execution provider nnapi)"),
      ),
    )
  }
}
