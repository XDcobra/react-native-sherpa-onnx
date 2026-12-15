package com.sherpaonnx.bridge

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableArray
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.errors.NativeCodedException

/**
 * Plain JNI maps / lists (String, Number, Boolean) -> React writables. The mirror of
 * `jni/jni_so_value.h`: a null list element is kept as a null (`pushNull`, like NSNull on iOS), a
 * null map value is an absent key. A value of any other type is never dropped silently: it fails
 * the whole conversion with a [NativeCodedException] carrying [internalCode], the module's
 * internal-error code.
 */
internal object JniWritables {
  fun map(raw: Map<*, *>, internalCode: String): WritableMap {
    val out = Arguments.createMap()
    for ((k, v) in raw) {
      val key = k as? String ?: throw unsupported(internalCode, "map key", k)
      when (v) {
        null -> Unit
        is String -> out.putString(key, v)
        is Boolean -> out.putBoolean(key, v)
        is Int -> out.putInt(key, v)
        is Number -> out.putDouble(key, v.toDouble())
        is Map<*, *> -> out.putMap(key, map(v, internalCode))
        is List<*> -> out.putArray(key, array(v, internalCode))
        else -> throw unsupported(internalCode, "value of '$key'", v)
      }
    }
    return out
  }

  fun array(raw: List<*>, internalCode: String): WritableArray {
    val out = Arguments.createArray()
    for (v in raw) {
      when (v) {
        null -> out.pushNull()
        is String -> out.pushString(v)
        is Boolean -> out.pushBoolean(v)
        is Int -> out.pushInt(v)
        is Number -> out.pushDouble(v.toDouble())
        is Map<*, *> -> out.pushMap(map(v, internalCode))
        is List<*> -> out.pushArray(array(v, internalCode))
        else -> throw unsupported(internalCode, "list element", v)
      }
    }
    return out
  }

  private fun unsupported(code: String, what: String, value: Any?) =
    NativeCodedException(code, "native result has an unsupported $what: ${value?.javaClass?.name}")
}
