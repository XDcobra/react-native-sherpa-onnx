package com.sherpaonnx.bridge

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.ProviderErrors

/** Consume the private success flag of a flat compute result (jni/jni_result.h). */
internal fun computePayload(raw: HashMap<String, Any>?): Map<String, Any> {
  checkNotNull(raw) { "Native compute returned null" }
  if (raw.remove("success") == true) return raw
  ProviderErrors.throwIfProviderFailure(raw)
  val message = raw["error"] as? String ?: "compute failed"
  NativeFailures.throwIfOutOfMemory(raw, message)
  val code = raw["errorCode"] as? String
  if (!code.isNullOrBlank()) throw NativeCodedException(code, message)
  error(message)
}
