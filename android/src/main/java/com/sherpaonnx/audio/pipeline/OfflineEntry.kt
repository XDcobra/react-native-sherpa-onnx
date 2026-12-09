package com.sherpaonnx.audio.pipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableMap
import java.io.Closeable

/**
 * Thin handle over shared C++ PaOfflineEntry (no Kotlin PCM SoT).
 * InMemory / MmapBacked names preserved for existing `when` / type checks.
 */
sealed class OfflineEntry : Closeable {
  abstract val bufferId: String
  abstract val sampleRate: Int
  abstract val channelCount: Int
  abstract val numSamples: Int
  abstract val storageKind: String

  val kind: String = "offlinePcmBuffer"
  /** Length in microseconds, from the frames (interleaved samples / channels). */
  val durationUs: Long
    get() = if (sampleRate > 0) {
      numSamples.toLong() / maxOf(channelCount, 1) * 1_000_000L / sampleRate
    } else {
      0L
    }

  fun toWritableMap(): WritableMap {
    val map = Arguments.createMap()
    map.putString("bufferId", bufferId)
    map.putString("kind", kind)
    map.putString("state", "immutable")
    map.putInt("sampleRate", sampleRate)
    map.putInt("channelCount", channelCount)
    map.putInt("numSamples", numSamples)
    map.putDouble("durationUs", durationUs.toDouble())
    map.putString("storageKind", storageKind)
    return map
  }

  /** The caller's file this buffer maps was changed in place: its reads fail until it is released. */
  val sourceModified: Boolean
    get() = AudioBufferNative.nativeOfflineSourceModified(bufferId)

  /**
   * Throws [PipelineAudioException] `AUDIO_BUFFER_SOURCE_MODIFIED` when [sourceModified];
   * returns an empty array when [bufferId] is unknown.
   */
  fun readAllSamples(): FloatArray =
    AudioBufferNative.nativeReadAllOfflineSamples(bufferId) ?: FloatArray(0)

  /**
   * Throws [PipelineAudioException] `AUDIO_BUFFER_SOURCE_MODIFIED` when [sourceModified];
   * returns an empty array when [bufferId] is unknown.
   */
  fun readSlice(startSample: Int, count: Int): FloatArray =
    AudioBufferNative.nativeReadOfflineSlice(bufferId, startSample, count) ?: FloatArray(0)

  /**
   * Copy offline samples into [out] at [outOffset]; returns samples written (RAM or mmap).
   * Throws [PipelineAudioException] `AUDIO_BUFFER_SOURCE_MODIFIED` or `AUDIO_BUFFER_NOT_FOUND`;
   * any other failed read returns 0.
   */
  fun readInto(startSample: Int, out: FloatArray, outOffset: Int, maxSamples: Int): Int {
    if (maxSamples <= 0 || outOffset < 0 || outOffset >= out.size) return 0
    return AudioBufferNative.nativeReadOfflineInto(
      bufferId,
      startSample,
      out,
      outOffset,
      maxSamples,
    )
  }

  fun releaseResources() {
    AudioBufferNative.nativeRelease(bufferId)
  }

  /**
   * Moves [samples] into this empty buffer. [producerSampleRate] > 0 relabels the buffer with the
   * rate the samples were produced at (a denoiser returns its model rate); 0 keeps the buffer's rate.
   * After a relabel, re-wrap the registry entry (`PipelineAudioRegistry.refreshOffline`).
   */
  fun tryAdoptSamples(samples: FloatArray, producerSampleRate: Int = 0): Boolean =
    AudioBufferNative.nativeAdoptIfEmpty(bufferId, samples, producerSampleRate)

  fun adoptSamples(pcm: FloatArray) {
    if (!tryAdoptSamples(pcm)) {
      throw IllegalStateException("Cannot adopt samples into $bufferId")
    }
  }

  fun createReader(): OfflineReader = NativeOfflineReader(this)

  override fun close() = releaseResources()

  /**
   * Compatibility alias for empty/output buffers and small RAM buffers.
   * [samples] materializes from C (remaining FloatArray copy path).
   */
  class InMemory(
    override val bufferId: String,
    override val sampleRate: Int,
    override val channelCount: Int,
  ) : OfflineEntry() {
    override val numSamples: Int
      get() = AudioBufferNative.nativeOfflineNumSamples(bufferId).coerceAtLeast(0)

    override val storageKind: String = "ram"

    val samples: FloatArray
      get() = readAllSamples()
  }

  /** Compatibility alias for file-backed / mmap offline buffers. */
  class MmapBacked(
    override val bufferId: String,
    override val sampleRate: Int,
    override val channelCount: Int,
    val filePath: String = "",
  ) : OfflineEntry() {
    override val numSamples: Int
      get() = AudioBufferNative.nativeOfflineNumSamples(bufferId).coerceAtLeast(0)

    override val storageKind: String = "mmap"
  }

  companion object {
    fun wrap(bufferId: String): OfflineEntry? {
      if (!AudioBufferNative.nativeIsOffline(bufferId)) return null
      val sr = AudioBufferNative.nativeOfflineSampleRate(bufferId)
      if (sr <= 0) return null
      val kind = AudioBufferNative.nativeOfflineStorageKind(bufferId) ?: "ram"
      val path = AudioBufferNative.nativeOfflineFilePath(bufferId) ?: ""
      // Native buffers can be stereo (interleaved), e.g. a mixer render.
      val channels = AudioBufferNative.nativeOfflineChannelCount(bufferId).takeIf { it > 0 } ?: 1
      return if (kind == "mmap" || path.isNotEmpty()) {
        MmapBacked(bufferId, sr, channels, path)
      } else {
        InMemory(bufferId, sr, channels)
      }
    }
  }
}

interface OfflineReader : Closeable {
  fun readSamples(out: FloatArray, offset: Int, maxSamples: Int): Int
  fun seekToSample(sampleIndex: Int)
}

typealias CloseableSampleReader = OfflineReader

private class NativeOfflineReader(private val entry: OfflineEntry) : OfflineReader {
  private var pos = 0

  /**
   * Throws [PipelineAudioException] `AUDIO_BUFFER_NOT_FOUND` when the buffer was released while
   * it plays (the same on iOS), and `AUDIO_BUFFER_SOURCE_MODIFIED` when the file it maps changed.
   */
  override fun readSamples(out: FloatArray, offset: Int, maxSamples: Int): Int {
    // One read of the length: a release between two reads must not slip past the check.
    val total = AudioBufferNative.nativeOfflineNumSamples(entry.bufferId)
    if (total < 0) {
      throw PipelineAudioException(
        PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
        "Offline buffer not found: ${entry.bufferId}",
      )
    }
    if (pos >= total || maxSamples <= 0 || offset < 0 || offset >= out.size) return 0
    val n = AudioBufferNative.nativeReadOfflineInto(entry.bufferId, pos, out, offset, maxSamples)
    pos += n
    return n
  }

  override fun seekToSample(sampleIndex: Int) {
    pos = sampleIndex.coerceIn(0, entry.numSamples)
  }

  override fun close() { /* no-op */ }
}
