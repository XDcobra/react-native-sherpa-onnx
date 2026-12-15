package com.sherpaonnx.detect

/** Non-React adapter for blocking Android system TTS detection. */
object DetectPaths {

  /** The non-blank string entries of the native paths map (any other value is dropped). */
  fun fromNative(raw: Any?): Map<String, String> {
    val source = raw as? Map<*, *> ?: return emptyMap()
    val out = LinkedHashMap<String, String>()
    for ((key, value) in source) {
      val path = value as? String
      if (key is String && !path.isNullOrBlank()) out[key] = path
    }
    return out
  }
}
