package com.sherpaonnx.audio.pipeline

import com.sherpaonnx.audio.TimeConv
import java.io.Closeable
import java.io.EOFException
import java.io.File
import java.io.RandomAccessFile
import java.nio.ByteBuffer
import java.nio.ByteOrder

/**
 * Metadata for a file-backed offline buffer.
 * Extracted from the WAV header without loading samples into memory.
 */
data class FileBackedMetadata(
  val sampleRate: Int,
  val numSamples: Int,
  val channelCount: Int,
  val bitsPerSample: Int,
  /** audioFormat: 1 = PCM int, 3 = IEEE float */
  val audioFormat: Int,
  /** Byte offset of the first sample in the file (after the WAV header). */
  val dataOffset: Long,
  /** Size of the data chunk in bytes. */
  val dataSize: Long
) {
  val durationUs: Long
    get() = TimeConv.framesToUs(numSamples.toLong(), sampleRate)
}

/**
 * Parse WAV header and return metadata. Returns null for unsupported formats.
 * Supports: 16-bit PCM mono, 32-bit float mono.
 */
internal fun parseWavHeader(filePath: String): FileBackedMetadata? {
  val file = File(filePath)
  if (!file.isFile) return null
  return try {
    RandomAccessFile(file, "r").use { readWavMetadata(it) }
  } catch (_: EOFException) {
    null
  }
}

private fun readWavMetadata(file: RandomAccessFile): FileBackedMetadata? {
  val length = file.length()
  if (length < 44) return null
  val riff = ByteArray(12)
  file.readFully(riff)
  if (String(riff, 0, 4, Charsets.US_ASCII) != "RIFF" ||
    String(riff, 8, 4, Charsets.US_ASCII) != "WAVE") return null

  var sampleRate = 0
  var blockAlign = 0
  var bitsPerSample = 0
  var audioFormat = 0
  val chunk = ByteArray(8)
  val chunkView = ByteBuffer.wrap(chunk).order(ByteOrder.LITTLE_ENDIAN)
  while (file.filePointer <= length - chunk.size) {
    file.readFully(chunk)
    val size = chunkView.getInt(4).toLong() and 0xFFFFFFFFL
    val offset = file.filePointer
    val available = length - offset
    val id = String(chunk, 0, 4, Charsets.US_ASCII)
    if (id != "data" && size > available) return null
    when (id) {
      "fmt " -> {
        val fmt = ByteArray(16)
        if (size < fmt.size) return null
        file.readFully(fmt)
        val fields = ByteBuffer.wrap(fmt).order(ByteOrder.LITTLE_ENDIAN)
        audioFormat = fields.getShort(0).toInt() and 0xFFFF
        val channelCount = fields.getShort(2).toInt() and 0xFFFF
        sampleRate = fields.getInt(4)
        blockAlign = fields.getShort(12).toInt() and 0xFFFF
        bitsPerSample = fields.getShort(14).toInt() and 0xFFFF
        if (sampleRate <= 0 || channelCount != 1) return null
        if (!((audioFormat == 1 && bitsPerSample == 16) ||
            (audioFormat == 3 && bitsPerSample == 32))) return null
        if (blockAlign != bitsPerSample / 8) return null
      }
      "data" -> {
        if (sampleRate == 0 || blockAlign == 0) return null
        val dataBytes = if (size == 0xFFFFFFFFL) available else minOf(size, available)
        val samples = dataBytes / blockAlign
        if (samples > Int.MAX_VALUE) return null
        return FileBackedMetadata(
          sampleRate, samples.toInt(), 1, bitsPerSample, audioFormat, offset, samples * blockAlign,
        )
      }
    }
    file.seek(offset + size + (size and 1))
  }
  return null
}

/**
 * Streaming reader for file-backed WAV data.
 * Reads samples in chunks without loading the entire file into memory.
 * Always outputs Float32 [-1, 1] regardless of source format.
 */
internal class FileBackedReader(
  filePath: String,
  private val metadata: FileBackedMetadata
) : Closeable {
  private val raf = RandomAccessFile(File(filePath), "r")
  private var currentSample = 0
  private val totalSamples = metadata.numSamples

  init {
    raf.seek(metadata.dataOffset)
  }

  /**
   * Read up to [maxSamples] float samples into [out] starting at [outOffset].
   * Returns the number of samples actually read (0 at EOF).
   */
  fun readSamples(out: FloatArray, outOffset: Int, maxSamples: Int): Int {
    if (currentSample >= totalSamples) return 0
    val toRead = minOf(maxSamples, totalSamples - currentSample)
    if (toRead <= 0) return 0

    when {
      metadata.audioFormat == 1 && metadata.bitsPerSample == 16 -> {
        val bytes = ByteArray(toRead * 2)
        raf.readFully(bytes)
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0 until toRead) {
          out[outOffset + i] = bb.short.toFloat() / 32768.0f
        }
      }
      metadata.audioFormat == 3 && metadata.bitsPerSample == 32 -> {
        val bytes = ByteArray(toRead * 4)
        raf.readFully(bytes)
        val bb = ByteBuffer.wrap(bytes).order(ByteOrder.LITTLE_ENDIAN)
        for (i in 0 until toRead) {
          out[outOffset + i] = bb.float
        }
      }
    }

    currentSample += toRead
    return toRead
  }

  /** Seek to a specific sample position. */
  fun seekToSample(sampleIndex: Int) {
    val clamped = sampleIndex.coerceIn(0, totalSamples)
    val bytesPerSample = metadata.bitsPerSample / 8
    raf.seek(metadata.dataOffset + clamped.toLong() * bytesPerSample)
    currentSample = clamped
  }

  override fun close() {
    raf.close()
  }
}
