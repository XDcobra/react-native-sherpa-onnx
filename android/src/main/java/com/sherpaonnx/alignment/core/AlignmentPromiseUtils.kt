package com.sherpaonnx.alignment.core

import com.sherpaonnx.errors.ProviderErrors
import com.facebook.react.bridge.Promise

internal object AlignmentPromiseUtils {
  fun rejectWithEmbeddedCode(
    promise: Promise,
    fallbackCode: String,
    rawMessage: String,
    error: Throwable? = null,
    report: String? = null,
  ) {
    val message = rawMessage.trim()
    val embeddedCode = message.substringBefore(':').trim()
    val code = if (embeddedCode.startsWith("ALIGNMENT_")) {
      embeddedCode
    } else {
      fallbackCode
    }
    // ALIGNMENT_PROVIDER_FAILED carries userInfo { provider, phase } (phase init: the attempts as well).
    ProviderErrors.reject(promise, code, message, error, report)
  }
}
