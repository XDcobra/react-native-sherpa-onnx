package com.sherpaonnx.stt.config

import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.InitModeModelPathsParser

/**
 * Parse `initializeStreamingStt(instanceId, options)` TurboModule map.
 *
 * No default lives here: [Parsed.options] holds only the keys the caller set (typed String /
 * Double / Boolean, rule times still in ms) and the shared C++ applies the defaults
 * (OnlineSttInitDefaults.h).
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
    /** The scalar options the caller set, keyed by their TS names. */
    val options: HashMap<String, Any>,
  )

  /** Scalar keys handed to the native init when present; the value type is read from the map. */
  private val SCALAR_KEYS = listOf(
    "modelType",
    "enableEndpoint",
    "decodingMethod",
    "maxActivePaths",
    "hotwordsScore",
    "numThreads",
    "provider",
    "dither",
    "blankPenalty",
    "debug",
    "rule1MustContainNonSilence",
    "rule1MinTrailingSilenceMs",
    "rule1MinUtteranceLengthMs",
    "rule2MustContainNonSilence",
    "rule2MinTrailingSilenceMs",
    "rule2MinUtteranceLengthMs",
    "rule3MustContainNonSilence",
    "rule3MinTrailingSilenceMs",
    "rule3MinUtteranceLengthMs",
  )

  private fun optionalString(options: ReadableMap, key: String): String? =
    if (options.hasKey(key) && options.getType(key) == ReadableType.String) options.getString(key) else null

  fun parse(options: ReadableMap): Parsed? {
    val core = InitModeModelPathsParser.parseCore(options) ?: return null

    val scalars = HashMap<String, Any>()
    for (key in SCALAR_KEYS) {
      if (!options.hasKey(key)) continue
      when (options.getType(key)) {
        ReadableType.String -> options.getString(key)?.let { scalars[key] = it }
        ReadableType.Number -> scalars[key] = options.getDouble(key)
        ReadableType.Boolean -> scalars[key] = options.getBoolean(key)
        else -> Unit
      }
    }

    return Parsed(
      initMode = core.initMode,
      modelDir = core.modelDir,
      modelPaths = core.modelPaths,
      hotwordsFile = optionalString(options, "hotwordsFile"),
      modelingUnit = optionalString(options, "modelingUnit"),
      bpeVocab = optionalString(options, "bpeVocab"),
      ruleFsts = optionalString(options, "ruleFsts"),
      ruleFars = optionalString(options, "ruleFars"),
      options = scalars,
    )
  }
}
