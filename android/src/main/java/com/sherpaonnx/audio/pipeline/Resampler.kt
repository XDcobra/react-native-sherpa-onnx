package com.sherpaonnx.audio.pipeline

/**
 * Linear interpolation for live microphone chunks. Whole-buffer conversions
 * (offline→offline, live→offline) use the band-limited native resampler
 * (`PaResample`).
 */
internal object Resampler {

  /**
   * Resample Int16 PCM via linear interpolation.
   * Returns the input unchanged if rates match.
   */
  fun resampleInt16(input: ShortArray, fromRate: Int, toRate: Int): ShortArray {
    if (fromRate == toRate) return input
    val ratio = fromRate.toDouble() / toRate
    val outLength = kotlin.math.round(input.size / ratio).toInt().coerceAtLeast(0)
    val result = ShortArray(outLength)
    for (i in 0 until outLength) {
      val srcIdx = i * ratio
      val idx0 = srcIdx.toInt().coerceIn(0, input.size - 1)
      val idx1 = (idx0 + 1).coerceAtMost(input.size - 1)
      val frac = (srcIdx - idx0).toFloat()
      val v0 = input[idx0].toInt()
      val v1 = input[idx1].toInt()
      result[i] = (v0 + (v1 - v0) * frac).toInt().toShort()
    }
    return result
  }
}
