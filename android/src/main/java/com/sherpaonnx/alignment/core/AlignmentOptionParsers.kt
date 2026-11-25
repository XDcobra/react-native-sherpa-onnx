package com.sherpaonnx.alignment.core

import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap

internal object AlignmentOptionParsers {
  data class PcmSliceDescriptor(
    val audioBufferId: String,
    val startSample: Int,
    val sampleCount: Int,
  )

  fun normalizeMode(mode: String): String {
    val normalized = mode.trim().lowercase()
    return when (normalized) {
      "proportional", "estimated", "accurate", "vad" -> normalized
      else -> throw IllegalArgumentException("Unsupported alignment mode: $mode")
    }
  }

  fun normalizeGranularity(granularity: String): String {
    val normalized = granularity.trim().lowercase()
    return when (normalized) {
      "", "sentence" -> "sentence"
      "word" -> "word"
      "character" -> "character"
      else -> throw IllegalArgumentException("Unsupported alignment granularity: $granularity")
    }
  }

  fun parseAlignmentModelPath(options: ReadableMap?): String {
    val p = options?.getString("modelPath")?.trim().orEmpty()
    if (p.isBlank()) {
      throw IllegalArgumentException(
        "ALIGNMENT_MODEL_MISSING: Provide options.modelPath for accurate alignment.",
      )
    }
    return p
  }

  /** Optional sidecar vocab.json path; empty when absent (native falls back to sidecar/default). */
  fun parseAlignmentVocabPath(options: ReadableMap?): String {
    return options?.getString("vocabPath")?.trim().orEmpty()
  }

  fun parseAlignmentProvider(options: ReadableMap?): String {
    return options?.getString("provider")?.trim().orEmpty()
  }

  fun parseAlignmentNumThreads(options: ReadableMap?): Int {
    if (options?.hasKey("numThreads") != true) {
      return 0
    }
    val raw = options.getDouble("numThreads")
    val intValue = raw.toInt()
    if (!raw.isFinite() || raw != intValue.toDouble() || intValue < 1) {
      throw IllegalArgumentException(
        "ALIGNMENT_OPTIONS_INVALID: numThreads must be an integer >= 1.",
      )
    }
    return intValue
  }

  fun parseOptionalNumThreads(numThreads: Double?): Int {
    if (numThreads == null) {
      return 0
    }
    val intValue = numThreads.toInt()
    if (!numThreads.isFinite() || numThreads != intValue.toDouble() || intValue < 1) {
      throw IllegalArgumentException(
        "ALIGNMENT_OPTIONS_INVALID: numThreads must be an integer >= 1.",
      )
    }
    return intValue
  }

  fun parseSegmentSampleCounts(options: ReadableMap?): IntArray {
    val direct = options?.getArray("segmentSampleCounts")
    if (direct != null) {
      return readableArrayToIntArray(direct)
    }

    val chunks = options?.getMap("chunks")
    val nested = chunks?.getArray("segmentSampleCounts")
    if (nested != null) {
      return readableArrayToIntArray(nested)
    }

    throw IllegalArgumentException(
      "ALIGNMENT_CHUNKS_MISSING: Provide options.segmentSampleCounts (or options.chunks.segmentSampleCounts) for estimated mode.",
    )
  }

  fun parseEstimatedSampleRate(
    options: ReadableMap?,
    fallbackSampleRate: Int,
  ): Int {
    val direct = if (options?.hasKey("sampleRate") == true) {
      options.getDouble("sampleRate")
    } else {
      Double.NaN
    }
    if (direct.isFinite() && direct > 0.0) {
      return direct.toInt()
    }

    val nested = options?.getMap("chunks")
    if (nested?.hasKey("sampleRate") == true) {
      val value = nested.getDouble("sampleRate")
      if (value.isFinite() && value > 0.0) {
        return value.toInt()
      }
    }

    return fallbackSampleRate
  }

  fun parseSegmentationBufferId(options: ReadableMap?): String {
    val direct = options?.getString("segmentationBufferId")?.trim().orEmpty()
    if (direct.isNotEmpty()) {
      return direct
    }
    val source = options?.getString("segmentationSource")?.trim().orEmpty()
    if (source == "vad") {
      throw IllegalArgumentException(
        "ALIGNMENT_FAILED: options.segmentationBufferId is required when segmentationSource='vad'.",
      )
    }
    throw IllegalArgumentException(
      "ALIGNMENT_FAILED: options.segmentationBufferId is required for mode=vad.",
    )
  }

  fun parseSegmentationSource(options: ReadableMap?): String {
    return options?.getString("segmentationSource")?.trim()?.lowercase().orEmpty()
  }

  fun parseMinAnchors(options: ReadableMap?, defaultValue: Int = 2): Int {
    val raw = options?.takeIf { it.hasKey("minAnchors") }?.getDouble("minAnchors")
    val value = if (raw == null || !raw.isFinite()) {
      defaultValue.toDouble()
    } else {
      raw
    }
    val intValue = value.toInt()
    if (value != intValue.toDouble() || intValue !in 1..10) {
      throw IllegalArgumentException(
        "ALIGNMENT_FAILED: options.minAnchors must be an integer between 1 and 10.",
      )
    }
    return intValue
  }

  fun parsePcmSliceDescriptor(pcm: ReadableMap?): PcmSliceDescriptor {
    val descriptor = pcm
      ?: throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm slice descriptor is required.",
      )

    val audioBufferId = descriptor.getString("audioBufferId")?.trim().orEmpty()
    if (audioBufferId.isEmpty()) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm.audioBufferId is required.",
      )
    }

    val startRaw = if (descriptor.hasKey("startSample")) {
      descriptor.getDouble("startSample")
    } else {
      Double.NaN
    }
    val countRaw = if (descriptor.hasKey("sampleCount")) {
      descriptor.getDouble("sampleCount")
    } else {
      Double.NaN
    }

    if (!startRaw.isFinite() || !countRaw.isFinite()) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm.startSample and pcm.sampleCount must be finite numbers.",
      )
    }

    val startSample = startRaw.toInt()
    val sampleCount = countRaw.toInt()
    if (startRaw != startSample.toDouble() || countRaw != sampleCount.toDouble()) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm.startSample and pcm.sampleCount must be integers.",
      )
    }
    if (startSample < 0 || sampleCount <= 0) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm slice must be within offline buffer bounds.",
      )
    }

    return PcmSliceDescriptor(
      audioBufferId = audioBufferId,
      startSample = startSample,
      sampleCount = sampleCount,
    )
  }

  private fun readableArrayToIntArray(array: ReadableArray): IntArray {
    val n = array.size()
    val out = IntArray(n)
    for (i in 0 until n) {
      out[i] = if (array.isNull(i)) {
        0
      } else {
        val v = array.getDouble(i)
        if (v.isFinite()) {
          if (v <= Int.MIN_VALUE.toDouble()) Int.MIN_VALUE
          else if (v >= Int.MAX_VALUE.toDouble()) Int.MAX_VALUE
          else v.toInt()
        } else {
          0
        }
      }
      if (out[i] < 0) {
        out[i] = 0
      }
    }
    return out
  }
}
