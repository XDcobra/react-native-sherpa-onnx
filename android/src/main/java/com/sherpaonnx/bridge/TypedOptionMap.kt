package com.sherpaonnx.bridge

import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType

/**
 * The marker for an option value that is not a string, number or boolean (an array, a map). It
 * crosses to the native option reader as an object of no known type, which the shared C++ parse
 * turns into an "unsupported value type" error, so Android rejects such a value exactly like iOS
 * instead of silently dropping it.
 */
internal object UnsupportedOptionValue

/**
 * The entries of [map] as the typed map the native option parsers read: a string stays a String, a
 * number stays a Double (never printed to text, so 123456789 or 1.2345678e7 keep their value), a
 * boolean stays a Boolean, a null value is skipped (unset) and an array or map becomes
 * [UnsupportedOptionValue]. Every other key of [skipKeys] is left out. No key list lives here: the
 * shared C++ owns the names, types and ranges, and ignores keys it does not know.
 */
internal fun typedOptionMap(map: ReadableMap?, skipKeys: Set<String> = emptySet()): HashMap<String, Any> {
  val out = HashMap<String, Any>()
  if (map == null) return out
  val keys = map.keySetIterator()
  while (keys.hasNextKey()) {
    val key = keys.nextKey()
    if (key in skipKeys) continue
    when (map.getType(key)) {
      ReadableType.String -> map.getString(key)?.let { out[key] = it }
      ReadableType.Boolean -> out[key] = map.getBoolean(key)
      ReadableType.Number -> out[key] = map.getDouble(key)
      ReadableType.Null -> Unit
      ReadableType.Array, ReadableType.Map -> out[key] = UnsupportedOptionValue
    }
  }
  return out
}
