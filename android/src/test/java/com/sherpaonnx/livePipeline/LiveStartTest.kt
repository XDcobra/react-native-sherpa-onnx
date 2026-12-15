package com.sherpaonnx.livePipeline

import com.sherpaonnx.errors.FakeProviderReader
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.errors.StartCodesId
import org.junit.After
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.JavaOnlyMap
import com.facebook.react.bridge.WritableMap
import org.junit.Assert.assertArrayEquals
import org.junit.Assert.assertEquals
import org.junit.Assert.assertTrue
import org.junit.Assert.fail
import org.junit.Before
import org.junit.Test

/** The packed start, and which cursors the lease gives back (with a fake native side). */
class LiveStartTest {
  private class FakeNative(
    private val result: LongArray?,
    private val failCode: String? = null,
    private val failRole: String? = null,
  ) : LiveStart.Native {
    var codesId = -1
    var specs = LongArray(0)
    var ids = emptyArray<String>()
    val releasedAudio = mutableListOf<Pair<String, Int>>()
    val releasedText = mutableListOf<Pair<String, Int>>()
    val unpinned = mutableListOf<Long>()

    override fun acquire(codesId: Int, specs: LongArray, ids: Array<String>): LongArray {
      this.codesId = codesId
      this.specs = specs
      this.ids = ids
      if (failCode != null) {
        throw if (failRole == null) {
          NativeCodedException(failCode, "no such buffer")
        } else {
          NativeCodedException(failCode, "no such buffer", ids[0], failRole, "liveAudio")
        }
      }
      return result!!
    }

    override fun releaseAudioCursor(bufferId: String, cursorId: Int) {
      releasedAudio += bufferId to cursorId
    }

    override fun releaseTextCursor(bufferId: String, cursorId: Int) {
      releasedText += bufferId to cursorId
    }

    override fun unpinLive(pin: Long) {
      unpinned += pin
    }
  }

  /** One result row (`LiveStartWire.h`): cursor, rate, kind, pin, start sample. */
  private fun row(cursor: Int, rate: Int, kind: Int, pin: Long = 0, start: Long = -1) =
    longArrayOf(cursor.toLong(), rate.toLong(), kind.toLong(), pin, start)

  private val audioText = row(7, 16000, LiveBufKind.LIVE_AUDIO) + row(3, 0, LiveBufKind.LIVE_TEXT)

  private val spec =
    LiveStartSpec(
      StartCodesId.Stt,
      LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true),
      LiveBufferSpec(
        LiveBufKind.LIVE_TEXT,
        LiveBufRole.OUT,
        LiveBufNeed.RECORDING,
        openCursor = true,
        optional = true,
        channels = 1,
      ),
    )

  private lateinit var saved: LiveStart.Native
  private lateinit var savedMap: () -> WritableMap

  @Before
  fun keepNative() {
    saved = LiveStart.native
    savedMap = LiveStart.newMap
  }

  @After
  fun restoreNative() {
    LiveStart.native = saved
    LiveStart.newMap = savedMap
  }

  @Test
  fun packsOneRowPerBufferWithTheRates() {
    val fake = FakeNative(audioText)
    LiveStart.native = fake
    LiveStart.acquire(spec, arrayOf("live_a", "txt_b"), intArrayOf(16000, 0))
    assertEquals(StartCodesId.Stt, fake.codesId)
    val none = (-1.0).toRawBits()
    assertArrayEquals(
      longArrayOf(
        LiveBufKind.LIVE_AUDIO.toLong(), LiveBufRole.IN.toLong(), LiveBufNeed.RECORDING.toLong(),
        16000, 0, 1, -1, none,
        LiveBufKind.LIVE_TEXT.toLong(), LiveBufRole.OUT.toLong(), LiveBufNeed.RECORDING.toLong(),
        0, 1, 3, -1, none,
      ),
      fake.specs,
    )
    assertArrayEquals(arrayOf("live_a", "txt_b"), fake.ids)
  }

  @Test
  fun closeReleasesOnlyTheCursorsNobodyClaimed() {
    val fake = FakeNative(audioText)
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
    val fake = FakeNative(row(9, 48000, LiveBufKind.LIVE_AUDIO) + row(-1, 0, LiveBufKind.LIVE_TEXT))
    LiveStart.native = fake
    val lease = LiveStart.acquire(spec, arrayOf("live_a", ""))
    lease.close()
    assertEquals(listOf("live_a" to 9), fake.releasedAudio)
    assertTrue(fake.releasedText.isEmpty())
  }

  @Test
  fun aBufferThatDoesNotQualifyThrowsTheNativeCode() {
    LiveStart.native = FakeNative(null, failCode = "STT_BUFFER_NOT_FOUND")
    try {
      LiveStart.acquire(spec, arrayOf("live_x", "txt_b"))
      fail("expected a coded failure")
    } catch (e: NativeCodedException) {
      assertEquals("STT_BUFFER_NOT_FOUND", e.code)
    }
  }

  @Test
  fun aMalformedNativeResultIsRefused() {
    val fake = FakeNative(longArrayOf(1))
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
    LiveStart.native = FakeNative(row(0, 0, 0) + row(0, 0, 0))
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
    assertEquals(LiveBufRole.OUT, spec.buffers[1].role)
  }

  private val pcmSpec =
    LiveStartSpec(
      StartCodesId.PcmPlayer,
      LiveBufferSpec(
        LiveBufKind.LIVE_AUDIO,
        LiveBufRole.IN,
        openCursor = true,
        pin = true,
        acceptOffline = true,
        channels = 1,
      ),
    )

  @Test
  fun packsThePinAndAcceptOfflineFlagsAndTheStartBits() {
    val fake = FakeNative(row(4, 16000, LiveBufKind.LIVE_AUDIO, pin = 99, start = 1))
    LiveStart.native = fake
    LiveStart.acquire(pcmSpec, arrayOf("live_a"), startUs = doubleArrayOf(62.5))
    assertEquals(
      (LiveStartSpec.FLAG_CURSOR or LiveStartSpec.FLAG_PIN or LiveStartSpec.FLAG_ACCEPT_OFFLINE)
        .toLong(),
      fake.specs[5],
    )
    assertEquals(1L, fake.specs[4])
    // The exact double travels: 62.5 us is one sample at 16 kHz, a truncated 62 would be none.
    assertEquals(62.5, Double.fromBits(fake.specs[7]), 0.0)
  }

  @Test
  fun aLeaseReportsKindPinAndStartAndUnpinsWhatNobodyClaimed() {
    val fake = FakeNative(row(4, 16000, LiveBufKind.LIVE_AUDIO, pin = 99, start = 1600))
    LiveStart.native = fake
    val lease = LiveStart.acquire(pcmSpec, arrayOf("live_a"))
    assertEquals(LiveBufKind.LIVE_AUDIO, lease.kind(0))
    assertEquals(99L, lease.pin(0))
    assertEquals(1600L, lease.startSample(0))
    lease.close()
    assertEquals(listOf(99L), fake.unpinned)
    assertEquals(listOf("live_a" to 4), fake.releasedAudio)
  }

  @Test
  fun aClaimedPinIsNotUnpinned() {
    val fake = FakeNative(row(4, 16000, LiveBufKind.LIVE_AUDIO, pin = 99))
    LiveStart.native = fake
    val lease = LiveStart.acquire(pcmSpec, arrayOf("live_a"))
    assertEquals(99L, lease.claimPin(0))
    assertEquals(4, lease.claimCursor(0))
    lease.close()
    assertTrue(fake.unpinned.isEmpty())
    assertTrue(fake.releasedAudio.isEmpty())
  }

  @Test
  fun aWorkerInputClaimsPinAndCursorTogether() {
    val fake = FakeNative(row(4, 16000, LiveBufKind.LIVE_AUDIO, pin = 99))
    LiveStart.native = fake
    val lease = LiveStart.acquire(pcmSpec, arrayOf("live_a"))
    val input = lease.liveAudioInput(0, "live_a")
    assertEquals("live_a", input.bufferId)
    // The worker that started owns both from here: the lease gives neither back.
    lease.claimInput(0)
    lease.close()
    assertTrue(fake.unpinned.isEmpty())
    assertTrue(fake.releasedAudio.isEmpty())
  }

  @Test
  fun aWorkerInputNobodyClaimedGoesBackWithTheLease() {
    val fake = FakeNative(row(4, 16000, LiveBufKind.LIVE_AUDIO, pin = 99))
    LiveStart.native = fake
    val lease = LiveStart.acquire(pcmSpec, arrayOf("live_a"))
    lease.liveAudioInput(0, "live_a")
    lease.close()
    assertEquals(listOf(99L), fake.unpinned)
    assertEquals(listOf("live_a" to 4), fake.releasedAudio)
  }

  @Test
  fun anOfflineSlotOfAnAcceptOfflineRoleHasNoCursorToRelease() {
    val fake = FakeNative(row(-1, 44100, LiveBufKind.OFFLINE_AUDIO, start = 0))
    LiveStart.native = fake
    val lease = LiveStart.acquire(pcmSpec, arrayOf("off_a"))
    assertEquals(LiveBufKind.OFFLINE_AUDIO, lease.kind(0))
    assertEquals(44100, lease.sampleRate(0))
    lease.close()
    assertTrue(fake.releasedAudio.isEmpty())
    assertTrue(fake.unpinned.isEmpty())
  }

  /** Records what a start answers its caller. */
  private class RecordingPromise : Promise {
    val rejectCodes = ArrayList<String?>()
    /** The userInfo of each coded rejection (null when none was given). */
    val userInfos = ArrayList<WritableMap?>()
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
      userInfos.add(null)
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
      userInfos.add(userInfo)
    }

    @Deprecated("Prefer passing a module-specific error code to JS.")
    override fun reject(message: String) {
      rejectCodes.add(null)
    }
  }

  @Test
  fun withLiveStartRejectsOnACodedFailureAndRunsNothing() {
    LiveStart.native = FakeNative(null, failCode = "STT_BUFFER_NOT_FOUND")
    val promise = RecordingPromise()
    var ran = false
    promise.withLiveStart(spec, arrayOf("live_x", "txt_b")) { ran = true }
    assertEquals(listOf<String?>("STT_BUFFER_NOT_FOUND"), promise.rejectCodes)
    assertEquals(listOf<WritableMap?>(null), promise.userInfos)
    assertTrue(!ran)
  }

  @Test
  fun withLiveStartPutsTheFailingBufferIntoUserInfo() {
    LiveStart.native = FakeNative(null, failCode = "STT_BUFFER_NOT_FOUND", failRole = "input")
    LiveStart.newMap = { JavaOnlyMap() }
    val promise = RecordingPromise()
    promise.withLiveStart(spec, arrayOf("live_x", "txt_b")) { fail("must not run") }
    assertEquals(listOf<String?>("STT_BUFFER_NOT_FOUND"), promise.rejectCodes)
    val info = promise.userInfos.single()!!
    assertEquals("live_x", info.getString("bufferId"))
    assertEquals("input", info.getString("bufferRole"))
    assertEquals("liveAudio", info.getString("bufferKind"))
  }

  @Test
  fun rejectCodedPutsTheBufferOfAnOfflineRunIntoUserInfo() {
    LiveStart.newMap = { JavaOnlyMap() }
    val promise = RecordingPromise()
    rejectCoded(
      promise,
      NativeCodedException("STT_BUFFER_KIND_MISMATCH", "not offline audio", "txt_off_1", "input", "offlineText"),
    )
    assertEquals(listOf<String?>("STT_BUFFER_KIND_MISMATCH"), promise.rejectCodes)
    val info = promise.userInfos.single()!!
    assertEquals("txt_off_1", info.getString("bufferId"))
    assertEquals("input", info.getString("bufferRole"))
    assertEquals("offlineText", info.getString("bufferKind"))
  }

  @Test
  fun rejectCodedPreservesSttProviderAndRunPhase() {
    val reader = ProviderErrors.providerReader
    val newMap = ProviderErrors.newMap
    try {
      FakeProviderReader.install()
      ProviderErrors.newMap = { JavaOnlyMap() }
      val promise = RecordingPromise()
      val message = "STT_PROVIDER_FAILED: Decode failed (execution provider nnapi)"
      rejectCoded(promise, NativeCodedException("STT_PROVIDER_FAILED", message))
      assertEquals(listOf<String?>("STT_PROVIDER_FAILED"), promise.rejectCodes)
      val info = promise.userInfos.single()!!
      assertEquals("nnapi", info.getString("provider"))
      assertEquals("run", info.getString("phase"))
    } finally {
      ProviderErrors.providerReader = reader
      ProviderErrors.newMap = newMap
    }
  }

  @Test
  fun rejectCodedWithoutABufferIsAPlainRejection() {
    val promise = RecordingPromise()
    rejectCoded(promise, NativeCodedException("STT_TRANSCRIBE_FAILED", "failed"))
    assertEquals(listOf<String?>("STT_TRANSCRIBE_FAILED"), promise.rejectCodes)
    assertEquals(listOf<WritableMap?>(null), promise.userInfos)
  }

  @Test
  fun withLiveStartClosesTheLeaseAfterANormalBlock() {
    val fake = FakeNative(audioText)
    LiveStart.native = fake
    RecordingPromise().withLiveStart(spec, arrayOf("live_a", "txt_b")) { lease ->
      lease.claimCursor(0)
    }
    assertTrue(fake.releasedAudio.isEmpty())
    assertEquals(listOf("txt_b" to 3), fake.releasedText)
  }

  @Test
  fun withLiveStartClosesTheLeaseOnANonLocalReturn() {
    val fake = FakeNative(audioText)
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
    val fake = FakeNative(audioText)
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
    val fake = FakeNative(row(5, 16000, LiveBufKind.LIVE_AUDIO))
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
