package com.sherpaonnx.audio.pipeline

import com.sherpaonnx.NativeLibrarySupport
import java.util.concurrent.CountDownLatch
import java.util.concurrent.Executors
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicLong
import org.junit.Assert.assertEquals
import org.junit.Test

class LiveInt16JvmTest {
  @Test
  fun concurrentInt16AndFloatProducersReportExactlyTheFramesTheyAppend() {
    NativeLibrarySupport.assumeNativeLibrary()
    val id = checkNotNull(AudioBufferNative.nativeCreateLive(16000, 1, 2.0, null, false, 0.0, false, 0))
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
