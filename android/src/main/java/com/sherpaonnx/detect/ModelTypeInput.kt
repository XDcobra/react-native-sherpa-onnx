package com.sherpaonnx.detect

/**
 * True for the "auto" sentinel of a `modelType` input: empty, or "auto" in any case with
 * surrounding whitespace. The native detect functions read the sentinel the same way
 * (`model_kinds::IsAutoModelType`), so a platform bridge decides auto versus explicit exactly
 * like the native side does.
 */
fun isAutoModelType(raw: String?): Boolean {
  val t = raw?.trim().orEmpty()
  return t.isEmpty() || t.equals("auto", ignoreCase = true)
}
