package com.sherpaonnx.livePipeline

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.StartCodesId
import org.junit.After
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Test

/** The packed start, and which cursors the lease gives back (with a fake native side). */
class LiveStartTest {
  private class FakeNative(private val result: IntArray?, private val failCode: String? = null) :
    LiveStart.Native {
    var codesId = -1
    var specs = IntArray(0)
    var ids = emptyArray<String>()
    val releasedAudio = mutableListOf<Pair<String, Int>>()
    val releasedText = mutableListOf<Pair<String, Int>>()

    override fun acquire(codesId: Int, specs: IntArray, ids: Array<String>): IntArray {
      this.codesId = codesId
      this.specs = specs
      this.ids = ids
      if (failCode != null) throw NativeCodedException(failCode, "no such buffer")
      return result!!
    }

    override fun releaseAudioCursor(bufferId: String, cursorId: Int) {
      releasedAudio += bufferId to cursorId
    }

    override fun releaseTextCursor(bufferId: String, cursorId: Int) {
      releasedText += bufferId to cursorId
    }
  }

  private val spec =
    LiveStartSpec(
      StartCodesId.SttOnline,
      LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true),
      LiveBufferSpec(
        LiveBufKind.LIVE_TEXT,
        LiveBufRole.OUT,
        LiveBufNeed.RECORDING,
        openCursor = true,
        optional = true,
        codesId = StartCodesId.SttOnlineTextOut,
        channels = 1,
      ),
    )

  private lateinit var saved: LiveStart.Native

  @Before
  fun keepNative() {
    saved = LiveStart.native
  }

  @After
  fun restoreNative() {
    LiveStart.native = saved
  }

  @Test
  fun packsOneRowPerBufferWithTheRates() {
    val fake = FakeNative(intArrayOf(7, 16000, 3, 0))
    LiveStart.native = fake
    LiveStart.acquire(spec, arrayOf("live_a", "txt_b"), intArrayOf(16000, 0))
    assertEquals(StartCodesId.SttOnline, fake.codesId)
    assertArrayEquals(
      intArrayOf(
        LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, 16000, 0, 1, -1,
        LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING, 0, 1, 3,
        StartCodesId.SttOnlineTextOut,
      ),
      fake.specs,
    )
    assertArrayEquals(arrayOf("live_a", "txt_b"), fake.ids)
  }

  @Test
  fun closeReleasesOnlyTheCursorsNobodyClaimed() {
    val fake = FakeNative(intArrayOf(7, 16000, 3, 0))
    LiveStart.native = fake
    val lease = LiveStart.acquire(spec, arrayOf("live_a", "txt_b"))
    assertEquals(7, lease.cursor(0))
    assertEquals(16000, lease.sampleRate(0))
    assertEquals(3, lease.cursor(1))
    assertEquals(7, lease.claimCursor(0))
    lease.close()
    assertTrue(fake.releasedAudio.isEmpty())
    assertEquals(listOf("txt_b" to 3), fake.releasedText)
    // Closing again releases nothing twice.
    lease.close()
    assertEquals(1, fake.releasedText.size)
  }

  @Test
  fun aFailedStartReleasesItsAudioCursor() {
    val fake = FakeNative(intArrayOf(9, 48000, -1, 0))
    LiveStart.native = fake
    val lease = LiveStart.acquire(spec, arrayOf("live_a", ""))
    lease.close()
    assertEquals(listOf("live_a" to 9), fake.releasedAudio)
    assertTrue(fake.releasedText.isEmpty())
  }

  @Test
  fun aBufferThatDoesNotQualifyThrowsTheNativeCode() {
    LiveStart.native = FakeNative(null, failCode = "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND")
    try {
      LiveStart.acquire(spec, arrayOf("live_x", "txt_b"))
      fail("expected a coded failure")
    } catch (e: NativeCodedException) {
      assertEquals("STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND", e.code)
    }
  }

  @Test
  fun aMalformedNativeResultIsRefused() {
    val fake = FakeNative(intArrayOf(1))
    LiveStart.native = fake
    try {
      LiveStart.acquire(spec, arrayOf("live_a", "txt_b"))
      fail("expected a refused result")
    } catch (e: IllegalStateException) {
      assertTrue(e.message!!.contains("malformed"))
    }
  }

  @Test
  fun oneIdAndOneRatePerBuffer() {
    LiveStart.native = FakeNative(intArrayOf(0, 0, 0, 0))
    try {
      LiveStart.acquire(spec, arrayOf("live_a"))
      fail("expected one id per buffer")
    } catch (e: IllegalArgumentException) {
      assertTrue(e.message!!.contains("one id"))
    }
    try {
      LiveStart.acquire(spec, arrayOf("live_a", "txt_b"), intArrayOf(16000))
      fail("expected one rate per buffer")
    } catch (e: IllegalArgumentException) {
      assertTrue(e.message!!.contains("one sample rate"))
    }
  }

  @Test
  fun theSpecKeepsItsBuffersInOrder() {
    assertEquals(2, spec.buffers.size)
    assertEquals(LiveBufKind.LIVE_AUDIO, spec.buffers[0].kind)
    assertEquals(StartCodesId.SttOnlineTextOut, spec.buffers[1].codesId)
  }

  /** Records what a start answers its caller. */
  private class RecordingPromise : Promise {
    val rejectCodes = ArrayList<String?>()
    var resolved = false

    override fun resolve(value: Any?) {
      resolved = true
    }

    override fun reject(code: String, message: String?) {
      rejectCodes.add(code)
    }

    override fun reject(code: String, throwable: Throwable?) {
      rejectCodes.add(code)
    }

    override fun reject(code: String, message: String?, throwable: Throwable?) {
      rejectCodes.add(code)
    }

    override fun reject(throwable: Throwable) {
      rejectCodes.add(null)
    }

    override fun reject(throwable: Throwable, userInfo: WritableMap) {
      rejectCodes.add(null)
    }

    override fun reject(code: String, userInfo: WritableMap) {
      rejectCodes.add(code)
    }

    override fun reject(code: String, throwable: Throwable?, userInfo: WritableMap) {
      rejectCodes.add(code)
    }

    override fun reject(code: String, message: String?, userInfo: WritableMap) {
      rejectCodes.add(code)
    }

    override fun reject(code: String?, message: String?, throwable: Throwable?, userInfo: WritableMap?) {
      rejectCodes.add(code)
    }

    @Deprecated("Prefer passing a module-specific error code to JS.")
    override fun reject(message: String) {
      rejectCodes.add(null)
    }
  }

  @Test
  fun withLiveStartRejectsOnACodedFailureAndRunsNothing() {
    LiveStart.native = FakeNative(null, failCode = "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND")
    val promise = RecordingPromise()
    var ran = false
    promise.withLiveStart(spec, arrayOf("live_x", "txt_b")) { ran = true }
    assertEquals(listOf<String?>("STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND"), promise.rejectCodes)
    assertTrue(!ran)
  }

  @Test
  fun withLiveStartClosesTheLeaseAfterANormalBlock() {
    val fake = FakeNative(intArrayOf(7, 16000, 3, 0))
    LiveStart.native = fake
    RecordingPromise().withLiveStart(spec, arrayOf("live_a", "txt_b")) { lease ->
      lease.claimCursor(0)
    }
    assertTrue(fake.releasedAudio.isEmpty())
    assertEquals(listOf("txt_b" to 3), fake.releasedText)
  }

  @Test
  fun withLiveStartClosesTheLeaseOnANonLocalReturn() {
    val fake = FakeNative(intArrayOf(7, 16000, 3, 0))
    LiveStart.native = fake
    fun start() {
      RecordingPromise().withLiveStart(spec, arrayOf("live_a", "txt_b")) { return }
    }
    start()
    assertEquals(listOf("live_a" to 7), fake.releasedAudio)
    assertEquals(listOf("txt_b" to 3), fake.releasedText)
  }

  @Test
  fun withLiveStartClosesTheLeaseWhenTheBlockThrows() {
    val fake = FakeNative(intArrayOf(7, 16000, 3, 0))
    LiveStart.native = fake
    try {
      RecordingPromise().withLiveStart(spec, arrayOf("live_a", "txt_b")) {
        throw IllegalStateException("worker did not start")
      }
      fail("expected the block's exception")
    } catch (e: IllegalStateException) {
      assertEquals("worker did not start", e.message)
    }
    assertEquals(listOf("live_a" to 7), fake.releasedAudio)
    assertEquals(listOf("txt_b" to 3), fake.releasedText)
  }

  @Test
  fun aRefusedMalformedResultStillGivesBackTheCursorsItCarries() {
    val fake = FakeNative(intArrayOf(5, 16000))
    LiveStart.native = fake
    try {
      LiveStart.acquire(spec, arrayOf("live_a", "txt_b"))
      fail("expected a refused result")
    } catch (e: IllegalStateException) {
      assertTrue(e.message!!.contains("malformed"))
    }
    assertEquals(listOf("live_a" to 5), fake.releasedAudio)
    assertTrue(fake.releasedText.isEmpty())
  }
}
