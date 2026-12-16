package com.sherpaonnx

import com.sherpaonnx.audio.pipeline.parseWavHeader

/** Reads mono PCM16 or float32 WAV metrics without decoding samples. */
internal object WavAudioMetricsReader {
  data class Metrics(val sampleRate: Int, val totalSamples: Int)

  fun readMetrics(absolutePath: String): Metrics? =
    parseWavHeader(absolutePath)?.let { Metrics(it.sampleRate, it.numSamples) }
}
