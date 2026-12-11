package com.sherpaonnx.errors

/**
 * A coded native failure: the shared C++ throws it through `so_throw_coded` (`jni/jni_coded.h`)
 * with the code and the message apart, so a caller rejects with
 * `promise.reject(e.code, e.message)` and never parses error text. The class name and its
 * `(String, String)` constructor are referenced from native code.
 */
class NativeCodedException(
  val code: String,
  message: String,
) : RuntimeException(message)
