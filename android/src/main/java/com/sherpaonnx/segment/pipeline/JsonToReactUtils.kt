package com.sherpaonnx.segment.pipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableArray
import com.facebook.react.bridge.WritableMap
import org.json.JSONArray
import org.json.JSONObject

/**
 * Utility to convert [JSONObject] and [JSONArray] recursively to React Native [WritableMap] and [WritableArray].
 *
 * Preserves explicit nulls and nested arrays for segment and preview payloads.
 */
internal object JsonToReactUtils : JsonToReactConverter(Arguments::createMap, Arguments::createArray)

internal open class JsonToReactConverter(
    private val newMap: () -> WritableMap,
    private val newArray: () -> WritableArray,
) {

    fun jsonObjectToWritableMap(jo: JSONObject): WritableMap {
        val map = newMap()
        val keys = jo.keys()
        while (keys.hasNext()) {
            val key = keys.next()
            if (jo.isNull(key)) {
                map.putNull(key)
                continue
            }
            when (val value = jo.get(key)) {
                is Boolean -> map.putBoolean(key, value)
                is Int -> map.putInt(key, value)
                is Number -> map.putDouble(key, value.toDouble())
                is String -> map.putString(key, value)
                is JSONObject -> map.putMap(key, jsonObjectToWritableMap(value))
                is JSONArray -> map.putArray(key, jsonArrayToWritableArray(value))
                // Fallback for types not explicitly handled
                else -> map.putString(key, value.toString())
            }
        }
        return map
    }

    fun jsonArrayToWritableArray(ja: JSONArray): WritableArray {
        val array = newArray()
        for (i in 0 until ja.length()) {
            if (ja.isNull(i)) {
                array.pushNull()
                continue
            }
            when (val value = ja.get(i)) {
                is Boolean -> array.pushBoolean(value)
                is Int -> array.pushInt(value)
                is Number -> array.pushDouble(value.toDouble())
                is String -> array.pushString(value)
                is JSONObject -> array.pushMap(jsonObjectToWritableMap(value))
                is JSONArray -> array.pushArray(jsonArrayToWritableArray(value))
                // Fallback for types not explicitly handled
                else -> array.pushString(value.toString())
            }
        }
        return array
    }
}
