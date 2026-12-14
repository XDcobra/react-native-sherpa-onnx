package com.sherpaonnx.detect

import com.facebook.react.bridge.WritableMap

/**
 * The `paths` of a native detect result on its way to JS. The native side builds the map from the
 * one key list of the result type (...ModelPathsToStringMap, put by PutPathsMap), so Kotlin keeps no
 * key list of its own: whatever key native puts reaches JS unchanged, and a path added native-side
 * needs no change here.
 */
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

  /**
   * Puts `paths` into [target] when the native result carries a paths map. An empty map is put
   * unless [omitEmpty] (the result types that never put an empty one).
   */
  fun putInto(target: WritableMap, nativeResult: Map<*, *>, omitEmpty: Boolean = false) {
    if (nativeResult["paths"] !is Map<*, *>) return
    val paths = fromNative(nativeResult["paths"])
    if (paths.isEmpty() && omitEmpty) return
    val out = com.facebook.react.bridge.Arguments.createMap()
    for ((key, value) in paths) out.putString(key, value)
    target.putMap("paths", out)
  }
}
