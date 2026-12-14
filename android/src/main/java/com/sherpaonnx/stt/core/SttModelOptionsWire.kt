package com.sherpaonnx.stt.core

import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType

/**
 * One `modelOptions.<block>` as the typed map the native parse reads: a string stays a String, a
 * number stays a Double (never printed to text, so 123456789 or 1.2345678e7 keep their value) and
 * a boolean stays a Boolean; null values are skipped. An empty block is null, the same as an
 * absent one. The shared C++ (`ParseSttModelOptions`) owns the keys, types and ranges.
 */
internal fun typedModelOptionsBlock(map: ReadableMap?): HashMap<String, Any>? {
  if (map == null) return null
  val out = HashMap<String, Any>()
  val keys = map.keySetIterator()
  while (keys.hasNextKey()) {
    val key = keys.nextKey()
    when (map.getType(key)) {
      ReadableType.String -> map.getString(key)?.let { out[key] = it }
      ReadableType.Boolean -> out[key] = map.getBoolean(key)
      ReadableType.Number -> out[key] = map.getDouble(key)
      else -> Unit
    }
  }
  return if (out.isEmpty()) null else out
}
