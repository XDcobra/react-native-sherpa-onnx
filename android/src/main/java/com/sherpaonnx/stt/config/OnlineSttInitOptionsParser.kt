package com.sherpaonnx.stt.config

import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.InitModeModelPathsParser
import com.sherpaonnx.bridge.typedOptionMap

/**
 * Parse `initializeStreamingStt(instanceId, options)` TurboModule map.
 *
 * No default and no key list lives here: [Parsed.options] holds every other entry the caller set,
 * typed (String / Double / Boolean, rule times still in ms; an array or map as an unsupported
 * entry the shared C++ rejects) and the shared C++ applies the defaults and ignores unknown keys
 * (sherpa-onnx-online-stt-init-defaults.h).
 */
internal object OnlineSttInitOptionsParser {
  data class Parsed(
    val initMode: String,
    val modelDir: String?,
    val modelPaths: Map<String, String>?,
    val hotwordsFile: String?,
    val modelingUnit: String?,
    val bpeVocab: String?,
    val ruleFsts: String?,
    val ruleFars: String?,
    /** The other options the caller set, keyed by their TS names. */
    val options: HashMap<String, Any>,
  )

  /** Keys the parser consumes itself; every other key is forwarded to the native init as typed. */
  private val OWN_KEYS = setOf(
    "initMode",
    "modelDir",
    "modelPaths",
    "hotwordsFile",
    "modelingUnit",
    "bpeVocab",
    "ruleFsts",
    "ruleFars",
  )

  private fun optionalString(options: ReadableMap, key: String): String? =
    if (options.hasKey(key) && options.getType(key) == ReadableType.String) options.getString(key) else null

  fun parse(options: ReadableMap): Parsed? {
    val core = InitModeModelPathsParser.parseCore(options) ?: return null

    return Parsed(
      initMode = core.initMode,
      modelDir = core.modelDir,
      modelPaths = core.modelPaths,
      hotwordsFile = optionalString(options, "hotwordsFile"),
      modelingUnit = optionalString(options, "modelingUnit"),
      bpeVocab = optionalString(options, "bpeVocab"),
      ruleFsts = optionalString(options, "ruleFsts"),
      ruleFars = optionalString(options, "ruleFars"),
      options = typedOptionMap(options, OWN_KEYS),
    )
  }
}
