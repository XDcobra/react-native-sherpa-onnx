package com.sherpaonnx.audio.pipeline

import com.sherpaonnx.WavAudioMetricsReader
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.nio.file.Files
import org.junit.Assert.assertEquals
import org.junit.Assert.assertNull
import org.junit.Test

class WavHeaderTest {
  @Test
  fun floatWavWithOddFormatChunkAndEmptyData() {
    val file = Files.createTempFile("wav-header", ".wav").toFile()
    try {
      for (frames in 0..1) {
        val header = ByteBuffer.allocate(46 + frames * 4).order(ByteOrder.LITTLE_ENDIAN)
        header.put("RIFF".toByteArray()).putInt(header.capacity() - 8)
        header.put("WAVEfmt ".toByteArray()).putInt(17)
        header.putShort(3).putShort(1).putInt(16000).putInt(64000).putShort(4).putShort(32)
        header.put(0).put(0) // fmt extension and pad
        header.put("data".toByteArray()).putInt(frames * 4)
        if (frames > 0) header.putFloat(0.25f)
        file.writeBytes(header.array())
        val metadata = checkNotNull(parseWavHeader(file.path))
        assertEquals(46L, metadata.dataOffset)
        assertEquals(frames, metadata.numSamples)
        assertEquals(frames * 62L, metadata.durationUs)
        assertEquals(WavAudioMetricsReader.Metrics(16000, frames), WavAudioMetricsReader.readMetrics(file.path))
        FileBackedReader(file.path, metadata).use { reader ->
          val output = FloatArray(1)
          assertEquals(frames, reader.readSamples(output, 0, 1))
          if (frames > 0) assertEquals(0.25f, output[0], 0.0f)
        }
        file.writeBytes(header.array().copyOf(header.capacity() - 1))
        if (frames == 0) {
          assertNull(WavAudioMetricsReader.readMetrics(file.path))
        } else {
          assertEquals(WavAudioMetricsReader.Metrics(16000, 0), WavAudioMetricsReader.readMetrics(file.path))
        }
      }
    } finally {
      file.delete()
    }
  }

  @Test
  fun oversizedAndStreamingSizesKeepOnlyCompleteFrames() {
    val file = Files.createTempFile("wav-oversized", ".wav").toFile()
    try {
      val header = ByteBuffer.allocate(49).order(ByteOrder.LITTLE_ENDIAN)
      header.put("RIFF".toByteArray()).putInt(41)
      header.put("WAVEfmt ".toByteArray()).putInt(16)
      header.putShort(1).putShort(1).putInt(16000).putInt(32000).putShort(2).putShort(16)
      header.put("data".toByteArray()).putInt(0)
      header.putShort(8192).putShort(-8192).put(0x7F)
      for (declared in intArrayOf(5, 8, -1)) {
        header.putInt(40, declared)
        file.writeBytes(header.array())
        val metadata = checkNotNull(parseWavHeader(file.path))
        assertEquals(4L, metadata.dataSize)
        assertEquals(125L, metadata.durationUs)
        assertEquals(WavAudioMetricsReader.Metrics(16000, 2), WavAudioMetricsReader.readMetrics(file.path))
        FileBackedReader(file.path, metadata).use { reader ->
          val output = FloatArray(3)
          assertEquals(2, reader.readSamples(output, 0, output.size))
          assertEquals(0.25f, output[0], 0.0f)
          assertEquals(-0.25f, output[1], 0.0f)
          assertEquals(0, reader.readSamples(output, 0, output.size))
        }
      }
    } finally {
      file.delete()
    }
  }
}
