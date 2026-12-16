package com.sherpaonnx.audio

internal object TimeConv {
  private const val MICROS_PER_SECOND = 1_000_000L

  fun framesToUs(frames: Long, sampleRate: Int): Long {
    if (sampleRate <= 0 || frames <= 0L) return 0L
    if (frames <= Long.MAX_VALUE / MICROS_PER_SECOND) {
      return frames * MICROS_PER_SECOND / sampleRate
    }
    val seconds = frames / sampleRate
    val micros = frames % sampleRate * MICROS_PER_SECOND / sampleRate
    return if (seconds > (Long.MAX_VALUE - micros) / MICROS_PER_SECOND) Long.MAX_VALUE
    else seconds * MICROS_PER_SECOND + micros
  }

  fun usToFrames(us: Double, sampleRate: Int): Long {
    if (!us.isFinite() || us <= 0 || sampleRate <= 0) return 0L
    return kotlin.math.ceil(us * sampleRate / MICROS_PER_SECOND - 1e-9).toLong()
  }
}
