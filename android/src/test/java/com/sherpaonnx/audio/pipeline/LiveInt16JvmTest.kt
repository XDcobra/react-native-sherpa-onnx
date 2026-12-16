package com.sherpaonnx.audio.pipeline

import com.sherpaonnx.NativeLibrarySupport
import java.nio.file.Files
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Test

class LiveInt16JvmTest {
  @Test
  fun microphoneInt16KeepsPhaseAcrossReadsAndUsesOnlyTheReadPrefix() {
    NativeLibrarySupport.assumeNativeLibrary()
    val id = checkNotNull(AudioBufferNative.nativeCreateLive(
      16000, 1, 2.0, "none", null, 0.0, null, 0.0, false, null, false, 0,
    ))
    val entry = LiveEntry(id, 16000)
    val origin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.MIC)
    val readBuffer = ShortArray(1024)
    try {
      repeat(10) { index ->
        assertEquals(LiveEntry.AppendResult.APPENDED, entry.tryAppendInt16Samples(
          readBuffer, 44100, origin, sampleCount = 1000,
        ))
        val expected = Math.round((index + 1) * 1000 * 16000.0 / 44100)
        assertEquals(expected + index, entry.totalSamplesWritten)
        entry.appendSamples(floatArrayOf(0f)) // Another source leaves the mic clock intact.
      }
    } finally {
      entry.releaseResources()
    }
  }

  @Test
  fun autoRetentionUsesAndKeepsTheSuppliedPath() {
    NativeLibrarySupport.assumeNativeLibrary()
    val directory = Files.createTempDirectory("audio-retention").toFile()
    val spool = directory.resolve("caller.wav")
    try {
      val id = checkNotNull(AudioBufferNative.nativeCreateLive(
        16000, 1, 2.0, "auto", spool.path, 0.0, null, 0.0, false, directory.path, false, 0,
      ))
      val entry = LiveEntry(id, 16000)
      try {
        assertEquals(spool.path, entry.spoolPath)
      } finally {
        entry.releaseResources()
      }
      assertTrue(spool.isFile)
    } finally {
      directory.deleteRecursively()
    }
  }

  @Test
  fun concurrentInt16AndFloatProducersReportExactlyTheFramesTheyAppend() {
    NativeLibrarySupport.assumeNativeLibrary()
    val id = checkNotNull(AudioBufferNative.nativeCreateLive(
      16000, 1, 2.0, "none", null, 0.0, null, 0.0, false, null, false, 0,
    ))
    val eventFrames = AtomicLong()
    val entry = LiveEntry(id, 16000, onFramesAppended = { eventFrames.addAndGet(it.frameCount.toLong()) })
    val start = CountDownLatch(1)
    val pool = Executors.newFixedThreadPool(3)
    try {
      val producers = listOf(
        pool.submit {
          start.await()
          val pcm = ShortArray(5000)
          repeat(100) { assertEquals(LiveEntry.AppendResult.APPENDED, entry.tryAppendInt16Samples(pcm)) }
        },
        pool.submit {
          start.await()
          val pcm = ShortArray(4100)
          repeat(100) { assertEquals(LiveEntry.AppendResult.APPENDED, entry.tryAppendInt16Samples(pcm, 8000)) }
        },
        pool.submit {
          start.await()
          val pcm = FloatArray(256)
          repeat(100) { assertEquals(256, entry.tryAppendSamplesCounted(pcm).written) }
        },
      )
      start.countDown()
      producers.forEach { it.get(20, TimeUnit.SECONDS) }
      entry.flushFramesAppendedEvents()
      val expected = 100L * (5000 + 8200 + 256)
      assertEquals(expected, entry.totalSamplesWritten)
      assertEquals(expected, eventFrames.get())
    } finally {
      pool.shutdownNow()
      entry.releaseResources()
    }
  }
}
