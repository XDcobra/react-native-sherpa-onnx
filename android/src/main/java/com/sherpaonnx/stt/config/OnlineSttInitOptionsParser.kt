package com.sherpaonnx.stt.config

import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.bridge.InitModeModelPathsParser

/** Parse `initializeStreamingStt(instanceId, options)` TurboModule map. */
internal object OnlineSttInitOptionsParser {
  data class Parsed(
    val initMode: String,
    val modelDir: String?,
    val modelPaths: Map<String, String>?,
    val modelType: String?,
    val enableEndpoint: Boolean?,
    val decodingMethod: String?,
    val maxActivePaths: Int?,
    val hotwordsFile: String?,
    val hotwordsScore: Double?,
    val modelingUnit: String?,
    val bpeVocab: String?,
    val numThreads: Double?,
    val provider: String?,
    val ruleFsts: String?,
    val ruleFars: String?,
    val dither: Double?,
    val blankPenalty: Double?,
    val debug: Boolean?,
    /** Endpoint rule times in seconds (sherpa); the bridge carries ms (`…Ms` keys). */
    val rule1MustContainNonSilence: Boolean?,
    val rule1MinTrailingSilence: Double?,
    val rule1MinUtteranceLength: Double?,
    val rule2MustContainNonSilence: Boolean?,
    val rule2MinTrailingSilence: Double?,
    val rule2MinUtteranceLength: Double?,
    val rule3MustContainNonSilence: Boolean?,
    val rule3MinTrailingSilence: Double?,
    val rule3MinUtteranceLength: Double?,
  )

  fun parse(options: ReadableMap): Parsed? {
    val core = InitModeModelPathsParser.parseCore(options) ?: return null

    return Parsed(
      initMode = core.initMode,
      modelDir = core.modelDir,
      modelPaths = core.modelPaths,
      modelType = core.modelType ?: if (options.hasKey("modelType")) options.getString("modelType") else null,
      enableEndpoint = if (options.hasKey("enableEndpoint")) options.getBoolean("enableEndpoint") else null,
      decodingMethod = if (options.hasKey("decodingMethod")) options.getString("decodingMethod") else null,
      maxActivePaths = if (options.hasKey("maxActivePaths")) options.getDouble("maxActivePaths").toInt() else null,
      hotwordsFile = if (options.hasKey("hotwordsFile")) options.getString("hotwordsFile") else null,
      hotwordsScore = if (options.hasKey("hotwordsScore")) options.getDouble("hotwordsScore") else null,
      modelingUnit = if (options.hasKey("modelingUnit")) options.getString("modelingUnit") else null,
      bpeVocab = if (options.hasKey("bpeVocab")) options.getString("bpeVocab") else null,
      numThreads = if (options.hasKey("numThreads")) options.getDouble("numThreads") else null,
      provider = if (options.hasKey("provider")) options.getString("provider") else null,
      ruleFsts = if (options.hasKey("ruleFsts")) options.getString("ruleFsts") else null,
      ruleFars = if (options.hasKey("ruleFars")) options.getString("ruleFars") else null,
      dither = if (options.hasKey("dither")) options.getDouble("dither") else null,
      blankPenalty = if (options.hasKey("blankPenalty")) options.getDouble("blankPenalty") else null,
      debug = if (options.hasKey("debug")) options.getBoolean("debug") else null,
      rule1MustContainNonSilence = if (options.hasKey("rule1MustContainNonSilence")) options.getBoolean("rule1MustContainNonSilence") else null,
      rule1MinTrailingSilence = if (options.hasKey("rule1MinTrailingSilenceMs")) options.getDouble("rule1MinTrailingSilenceMs") / 1000.0 else null,
      rule1MinUtteranceLength = if (options.hasKey("rule1MinUtteranceLengthMs")) options.getDouble("rule1MinUtteranceLengthMs") / 1000.0 else null,
      rule2MustContainNonSilence = if (options.hasKey("rule2MustContainNonSilence")) options.getBoolean("rule2MustContainNonSilence") else null,
      rule2MinTrailingSilence = if (options.hasKey("rule2MinTrailingSilenceMs")) options.getDouble("rule2MinTrailingSilenceMs") / 1000.0 else null,
      rule2MinUtteranceLength = if (options.hasKey("rule2MinUtteranceLengthMs")) options.getDouble("rule2MinUtteranceLengthMs") / 1000.0 else null,
      rule3MustContainNonSilence = if (options.hasKey("rule3MustContainNonSilence")) options.getBoolean("rule3MustContainNonSilence") else null,
      rule3MinTrailingSilence = if (options.hasKey("rule3MinTrailingSilenceMs")) options.getDouble("rule3MinTrailingSilenceMs") / 1000.0 else null,
      rule3MinUtteranceLength = if (options.hasKey("rule3MinUtteranceLengthMs")) options.getDouble("rule3MinUtteranceLengthMs") / 1000.0 else null,
    )
  }
}
