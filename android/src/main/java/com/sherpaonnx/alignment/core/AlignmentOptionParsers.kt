package com.sherpaonnx.alignment.core

import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.errors.NativeCodedException

internal object AlignmentOptionParsers {
  data class PcmSliceDescriptor(
    val audioBufferId: String,
    val startSample: Double,
    val sampleCount: Double,
  )

  fun segmentSampleCounts(options: ReadableMap?): DoubleArray? {
    val key = "segmentSampleCounts"
    val array = options?.takeIf { it.hasKey(key) && it.getType(key) == ReadableType.Array }?.getArray(key)
      ?: chunks(options)?.takeIf { it.hasKey(key) && it.getType(key) == ReadableType.Array }?.getArray(key)
      ?: return null
    return DoubleArray(array.size()) { i ->
      if (array.getType(i) == ReadableType.Number) array.getDouble(i) else Double.NaN
    }
  }

  fun estimatedSampleRate(options: ReadableMap?, fallbackSampleRate: Int): Double {
    val direct = number(options, "sampleRate")
    if (direct.isFinite() && direct > 0.0) return direct
    val nested = number(chunks(options), "sampleRate")
    if (nested.isFinite() && nested > 0.0) return nested
    return fallbackSampleRate.toDouble()
  }

  fun parseSegmentationBufferId(options: ReadableMap?): String {
    val key = "segmentationBufferId"
    val id = options?.takeIf { it.hasKey(key) && it.getType(key) == ReadableType.String }
      ?.getString(key)?.trim().orEmpty()
    if (id.isNotEmpty()) return id
    throw NativeCodedException(
      "ALIGNMENT_FAILED",
      "options.segmentationBufferId is required for mode=vad.",
    )
  }

  fun pcmSliceDescriptor(pcm: ReadableMap): PcmSliceDescriptor {
    val key = "audioBufferId"
    return PcmSliceDescriptor(
      audioBufferId = pcm.takeIf { it.hasKey(key) && it.getType(key) == ReadableType.String }
        ?.getString(key)?.trim().orEmpty(),
      startSample = number(pcm, "startSample"),
      sampleCount = number(pcm, "sampleCount"),
    )
  }

  private fun chunks(options: ReadableMap?): ReadableMap? =
    options?.takeIf { it.hasKey("chunks") && it.getType("chunks") == ReadableType.Map }?.getMap("chunks")

  private fun number(map: ReadableMap?, key: String): Double =
    if (map?.hasKey(key) == true && map.getType(key) == ReadableType.Number) map.getDouble(key) else Double.NaN
}
