package com.sherpaonnx.segment.pipeline

import com.sherpaonnx.common.SpoolingMode
import com.sherpaonnx.NativeLibrarySupport
import java.util.concurrent.atomic.AtomicInteger
import org.junit.After
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Before
import org.junit.Test

class LiveSegmentEntryCommitListenerTest {

  private lateinit var entry: LiveSegmentEntry

  @Before
  fun createEntry() {
    NativeLibrarySupport.assumeNativeLibrary()
    val id = requireNotNull(
      SegmentBufferNative.nativeCreateLive("audio_live_test", 32, "off", null, true, 0, false, 0)
    )
    entry = LiveSegmentEntry(bufferId = id, spoolingMode = SpoolingMode.OFF)
  }

  @After
  fun releaseEntry() {
    if (::entry.isInitialized) entry.release()
  }

  @Test
  fun commitWakeFiresAfterPublication() {
    val callbacks = AtomicInteger(0)
    entry.addCommitWakeListener {
      assertEquals(1, entry.segmentCount())
      callbacks.incrementAndGet()
    }

    entry.appendSegment(
      kind = "speech",
      sourceAudioBufferId = "audio_live_test",
      startSample = 0,
      endSample = 1600,
      sampleRate = 16000,
      durationUs = 100_000L,
      confidence = null,
      payloadJson = """{"source":"manual"}""",
    )

    assertEquals(1, callbacks.get())
  }

  @Test
  fun forcedEventUsesTheNativeCommitPath() {
    SegmentBufferNative.nativeInit(requireNotNull(System.getProperty("java.io.tmpdir")))
    val previous = SegmentBufferEventBridge.emitSegmentAppended
    var event: Map<String, Any?>? = null
    SegmentBufferEventBridge.emitSegmentAppended = { event = it }
    try {
      val (id, index) = entry.appendSegment(
        kind = "alignment",
        sourceAudioBufferId = "audio_live_test",
        startSample = 0,
        endSample = 1600,
        sampleRate = 16000,
        durationUs = 100_000L,
        confidence = null,
        payloadJson = null,
        forceEmitAppendedEvent = true,
      )
      assertEquals(id, event?.get("segmentId"))
      assertEquals(index, event?.get("segmentIndex"))
    } finally {
      SegmentBufferEventBridge.emitSegmentAppended = previous
    }
  }

  @Test
  fun removeCommitWakeListener_stopsCallbacks() {
    val callbacks = AtomicInteger(0)

    val token = entry.addCommitWakeListener {
      callbacks.incrementAndGet()
    }

    entry.appendSegment(
      kind = "speech",
      sourceAudioBufferId = "audio_live_test",
      startSample = 0,
      endSample = 1600,
      sampleRate = 16000,
      durationUs = 100_000L,
      confidence = null,
      payloadJson = """{"source":"manual"}""",
    )
    entry.removeCommitWakeListener(token)
    entry.appendSegment(
      kind = "speech",
      sourceAudioBufferId = "audio_live_test",
      startSample = 1600,
      endSample = 3200,
      sampleRate = 16000,
      durationUs = 100_000L,
      confidence = null,
      payloadJson = """{"source":"manual"}""",
    )

    assertEquals(1, callbacks.get())
  }

  @Test
  fun finalize_blocksFurtherCommits() {
    val callbacks = AtomicInteger(0)

    entry.addCommitWakeListener {
      callbacks.incrementAndGet()
    }

    entry.appendSegment(
      kind = "speech",
      sourceAudioBufferId = "audio_live_test",
      startSample = 0,
      endSample = 1600,
      sampleRate = 16000,
      durationUs = 100_000L,
      confidence = null,
      payloadJson = """{"source":"manual"}""",
    )
    entry.finalize_()

    val failed = runCatching {
      entry.appendSegment(
        kind = "speech",
        sourceAudioBufferId = "audio_live_test",
        startSample = 1600,
        endSample = 3200,
        sampleRate = 16000,
        durationUs = 100_000L,
        confidence = null,
        payloadJson = """{"source":"manual"}""",
      )
    }.isFailure

    assertTrue(failed)
    assertEquals(1, callbacks.get())
  }
}
