package com.sherpaonnx.bridge

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableArray
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.errors.NativeCodedException

/** VAD and alignment use success for JNI control only. */
internal fun initPayloadWithoutSuccess(raw: HashMap<String, Any>): Map<String, Any> {
  check(raw.remove("success") == true) { "Expected a successful native init" }
  return raw
}

/**
 * JNI maps and lists to React writables. Lists always preserve null positions. Unsupported
 * types fail the conversion with a [NativeCodedException] carrying the module's error code.
 */
internal object JniWritables : WritableConverter(Arguments::createMap, Arguments::createArray)

// Inject the factories so the same recursion can run with JavaOnlyMap/Array on the JVM.
internal open class WritableConverter(
  private val newMap: () -> WritableMap,
  private val newArray: () -> WritableArray,
) {
  // The JNI converter omits absent keys. Every remaining null is an explicit JS null.
  fun soValueMap(raw: Map<*, *>, internalCode: String): WritableMap =
    map(raw, internalCode, keepNulls = true)

  fun soValueMapArray(rows: List<Map<*, *>>, internalCode: String): WritableArray =
    newArray().apply {
      for (row in rows) pushMap(soValueMap(row, internalCode))
    }

  // Preserve null omission for hand-built PDF and document structure maps.
  fun map(raw: Map<*, *>, internalCode: String): WritableMap =
    map(raw, internalCode, keepNulls = false)

  private fun map(raw: Map<*, *>, internalCode: String, keepNulls: Boolean): WritableMap {
    val out = newMap()
    for ((k, v) in raw) {
      val key = k as? String ?: throw unsupported(internalCode, "map key", k)
      when (v) {
        null -> if (keepNulls) out.putNull(key)
        is String -> out.putString(key, v)
        is Boolean -> out.putBoolean(key, v)
        is Int -> out.putInt(key, v)
        is Number -> out.putDouble(key, v.toDouble())
        is Map<*, *> -> out.putMap(key, map(v, internalCode, keepNulls))
        is FloatArray -> out.putArray(key, array(v))
        is LongArray -> out.putArray(key, array(v))
        is IntArray -> out.putArray(key, array(v))
        is List<*> -> out.putArray(key, array(v, internalCode, keepNulls))
        else -> throw unsupported(internalCode, "value of '$key'", v)
      }
    }
    return out
  }

  private fun array(raw: List<*>, internalCode: String, keepNulls: Boolean): WritableArray {
    val out = newArray()
    for (v in raw) {
      when (v) {
        null -> out.pushNull()
        is String -> out.pushString(v)
        is Boolean -> out.pushBoolean(v)
        is Int -> out.pushInt(v)
        is Number -> out.pushDouble(v.toDouble())
        is Map<*, *> -> out.pushMap(map(v, internalCode, keepNulls))
        is FloatArray -> out.pushArray(array(v))
        is LongArray -> out.pushArray(array(v))
        is IntArray -> out.pushArray(array(v))
        is List<*> -> out.pushArray(array(v, internalCode, keepNulls))
        else -> throw unsupported(internalCode, "list element", v)
      }
    }
    return out
  }

  private fun array(raw: FloatArray) = newArray().apply {
    for (v in raw) pushDouble(v.toDouble())
  }

  private fun array(raw: LongArray) = newArray().apply {
    for (v in raw) pushDouble(v.toDouble())
  }

  private fun array(raw: IntArray) = newArray().apply {
    for (v in raw) pushInt(v)
  }

  private fun unsupported(code: String, what: String, value: Any?) =
    NativeCodedException(code, "native result has an unsupported $what: ${value?.javaClass?.name}")
}
