package com.sherpaonnx.tts.config

import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap

/**
 * ReadableMap -> native converters of the TTS generation options. Converters only: the shared C++
 * (`sherpa-onnx-tts-generation-options.h`) owns the keys, defaults, ranges, the `extra` and `lang`
 * merge and the model type policy; nothing is parsed or defaulted here.
 */
internal object TtsGenerationOptionsBridge {
  /** Keys that cross as arrays or maps beside the scalar option map. */
  private val SEPARATE_KEYS = setOf("extra", "phonemeCodepoints", "tokens")

  /** The scalar options (sid, speed, silenceScale, numSteps, lang, referenceAudioBufferId, ...). */
  fun scalars(options: ReadableMap?): HashMap<String, Any> = typedOptionMap(options, SEPARATE_KEYS)

  /** The `extra` map with its values typed (a number stays a number; the C++ makes the text). */
  fun extra(options: ReadableMap?): HashMap<String, Any>? {
    if (options == null || !options.hasKey("extra") || options.getType("extra") != ReadableType.Map) return null
    return options.getMap("extra")?.let { typedOptionMap(it) }
  }

  fun phonemeCodepoints(options: ReadableMap?): Array<IntArray>? {
    val outer = nestedArray(options, "phonemeCodepoints") ?: return null
    if (outer.size() == 0) return null
    return Array(outer.size()) { i ->
      val inner = outer.getArray(i) ?: return@Array intArrayOf()
      IntArray(inner.size()) { j -> inner.getDouble(j).toInt() }
    }
  }

  fun tokens(options: ReadableMap?): Array<Array<String>>? {
    val outer = nestedArray(options, "tokens") ?: return null
    if (outer.size() == 0) return null
    return Array(outer.size()) { i ->
      val inner = outer.getArray(i) ?: return@Array emptyArray()
      Array(inner.size()) { j -> inner.getString(j).orEmpty() }
    }
  }

  /** Phonemes or tokens as input (a batch run may then have an empty text). */
  fun hasPhonemeInput(options: ReadableMap?): Boolean = phonemeCodepoints(options) != null || tokens(options) != null

  private fun nestedArray(options: ReadableMap?, key: String): ReadableArray? {
    if (options == null || !options.hasKey(key) || options.isNull(key)) return null
    return options.getArray(key)
  }
}
