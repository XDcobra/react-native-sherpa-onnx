package com.sherpaonnx.errors

/**
 * A coded native failure: the shared C++ throws it through `so_throw_coded` (`jni/jni_coded.h`)
 * with the code and the message apart, so a caller rejects with
 * `promise.reject(e.code, e.message)` and never parses error text. A failed buffer check of a
 * pipeline start also names the buffer ([bufferId], [bufferRole] `input` / `output` /
 * `auxiliary`, [bufferKind] `liveAudio` / `liveText` / ...), which the starter hands to JS as
 * `userInfo`. The class name and its two constructors are referenced from native code.
 */
class NativeCodedException(
  val code: String,
  message: String,
  val bufferId: String?,
  val bufferRole: String?,
  val bufferKind: String?,
) : RuntimeException(message) {
  constructor(code: String, message: String) : this(code, message, null, null, null)
}
