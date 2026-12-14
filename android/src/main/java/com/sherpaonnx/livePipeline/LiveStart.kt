package com.sherpaonnx.livePipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.SherpaOnnxNativeLoader
import com.sherpaonnx.audio.pipeline.AudioBufferNative
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.text.pipeline.TextBufferNative

/**
 * Kotlin mirrors of the shared C++ enums of a start (`cpp/common/BufAccess.h`) and of the
 * packed row layout (`cpp/common/LiveStartWire.h`). The values are an ABI between Kotlin and
 * C++; `src/__tests__/startCodesIdAbi.test.ts` fails when the two sides differ.
 */
internal object LiveBufKind {
  const val LIVE_AUDIO: Int = 0
  const val OFFLINE_AUDIO: Int = 1
  const val LIVE_TEXT: Int = 2
  const val OFFLINE_TEXT: Int = 3
  const val LIVE_SEG: Int = 4
  const val OFFLINE_SEG: Int = 5
}

internal object LiveBufRole {
  const val IN: Int = 0
  const val OUT: Int = 1
  const val AUX: Int = 2
}

internal object LiveBufNeed {
  const val ANY: Int = 0
  const val RECORDING: Int = 1
  const val FINISHED: Int = 2
}

/** One buffer of a start, in the order the shared check reports failures (in-roles first). */
internal data class LiveBufferSpec(
  val kind: Int,
  val role: Int,
  val need: Int = LiveBufNeed.ANY,
  /** Live audio or live text only: the start opens a cursor the worker reads with. */
  val openCursor: Boolean = false,
  /** An empty id skips the buffer. */
  val optional: Boolean = false,
  /**
   * Audio only: the index of an earlier audio buffer of the start whose sample rate this one must
   * have (an output that follows its input's rate); -1 = none.
   */
  val rateOf: Int = -1,
  /** Expected channel count; 0 accepts any. */
  val channels: Int = 0,
  /** Live audio with a cursor: the lease also carries a pin of the entry for pinned drains. */
  val pin: Boolean = false,
  /**
   * Live audio only: the role also takes an offline audio buffer (classified natively; the lease
   * reports the kind it became).
   */
  val acceptOffline: Boolean = false,
)

/**
 * The buffers of one starter, built once per feature. Its codes come from the C++ table of
 * [codesId] (one per module, [com.sherpaonnx.errors.StartCodesId]); no code string lives in
 * Kotlin.
 */
internal class LiveStartSpec(val codesId: Int, vararg buffers: LiveBufferSpec) {
  val buffers: List<LiveBufferSpec> = buffers.toList()

  /**
   * The packed rows (`LiveStartWire.h`); [sampleRates] holds the expected rate per buffer (0 =
   * any), [startUs] the start position per buffer in microseconds (negative or NaN = none).
   */
  fun pack(sampleRates: IntArray?, startUs: DoubleArray? = null): LongArray {
    require(sampleRates == null || sampleRates.size == buffers.size) {
      "one sample rate per buffer"
    }
    require(startUs == null || startUs.size == buffers.size) { "one start position per buffer" }
    val out = LongArray(buffers.size * SPEC_STRIDE)
    buffers.forEachIndexed { i, b ->
      val row = i * SPEC_STRIDE
      out[row] = b.kind.toLong()
      out[row + 1] = b.role.toLong()
      out[row + 2] = b.need.toLong()
      out[row + 3] = (sampleRates?.get(i) ?: 0).toLong()
      out[row + 4] = b.channels.toLong()
      out[row + 5] = flagsOf(b).toLong()
      out[row + 6] = b.rateOf.toLong()
      out[row + 7] = (startUs?.get(i) ?: NO_START_US).toRawBits()
    }
    return out
  }

  private fun flagsOf(b: LiveBufferSpec): Int =
    (if (b.openCursor) FLAG_CURSOR else 0) or
      (if (b.optional) FLAG_OPTIONAL else 0) or
      (if (b.pin) FLAG_PIN else 0) or
      (if (b.acceptOffline) FLAG_ACCEPT_OFFLINE else 0)

  companion object {
    const val SPEC_STRIDE: Int = 8
    const val RESULT_STRIDE: Int = 5
    const val FLAG_CURSOR: Int = 1
    const val FLAG_OPTIONAL: Int = 2
    const val FLAG_PIN: Int = 4
    const val FLAG_ACCEPT_OFFLINE: Int = 8

    /** Result columns (`LiveStartWire.h` kRes*). */
    const val RES_CURSOR: Int = 0
    const val RES_SAMPLE_RATE: Int = 1
    const val RES_KIND: Int = 2
    const val RES_PIN: Int = 3
    const val RES_START_SAMPLE: Int = 4

    /** "No start position" in the start column. */
    const val NO_START_US: Double = -1.0
  }
}

/** JNI of the one start crossing (`cpp/jni/livestart/sherpa-onnx-livestart-jni.cpp`). */
internal object LiveStartNative {
  init {
    SherpaOnnxNativeLoader.ensureLoaded()
  }

  /**
   * Checks every buffer and opens the requested cursors and pins in one call. Returns one row of
   * [LiveStartSpec.RESULT_STRIDE] longs per buffer (cursor id or -1, audio sample rate, kind,
   * pin or 0, start sample or -1); the cursors and pins belong to the caller.
   * @throws NativeCodedException with the module's code when a buffer does not qualify.
   */
  @JvmStatic external fun nativeAcquire(codesId: Int, specs: LongArray, ids: Array<String>): LongArray

  /**
   * The look after a refused write into a pipeline's live output of [kind] ([LiveBufKind]):
   * true when it is finalized, false while it still records.
   * @throws NativeCodedException with the module's code and the buffer (role `output`) when the
   *   output went away (released, or a moved audio buffer).
   */
  @JvmStatic external fun nativeOutputLook(codesId: Int, kind: Int, bufferId: String): Boolean
}

/**
 * The buffers of a successful start. The cursors stay with the lease until [claimCursor] hands
 * one over (to a worker that started); [close] releases every cursor nobody claimed, so a start
 * that fails after the check leaves none behind (a later move would fail with
 * `AUDIO_TRANSFER_CURSORS_ACTIVE`).
 */
internal class LiveStartLease internal constructor(
  private val spec: LiveStartSpec,
  private val ids: Array<String>,
  private val result: LongArray,
  private val native: LiveStart.Native,
) : AutoCloseable {
  private val claimed = BooleanArray(spec.buffers.size)
  private val pinClaimed = BooleanArray(spec.buffers.size)

  private fun column(index: Int, col: Int, fallback: Long): Long =
    result.getOrElse(index * LiveStartSpec.RESULT_STRIDE + col) { fallback }

  /** The cursor of buffer [index] (-1 when none), still owned by the lease. */
  fun cursor(index: Int): Int = column(index, LiveStartSpec.RES_CURSOR, -1).toInt()

  /** The sample rate of audio buffer [index] (0 for other kinds). */
  fun sampleRate(index: Int): Int = column(index, LiveStartSpec.RES_SAMPLE_RATE, 0).toInt()

  /** The [LiveBufKind] buffer [index] became (an accept-offline role may become offline audio). */
  fun kind(index: Int): Int =
    column(index, LiveStartSpec.RES_KIND, spec.buffers[index].kind.toLong()).toInt()

  /** The pin of buffer [index] (0 when none), still owned by the lease. */
  fun pin(index: Int): Long = column(index, LiveStartSpec.RES_PIN, 0)

  /** The start sample of buffer [index] (-1 when no start position was asked). */
  fun startSample(index: Int): Long = column(index, LiveStartSpec.RES_START_SAMPLE, -1)

  /** Hands the cursor of buffer [index] to the caller, who releases it from now on. */
  fun claimCursor(index: Int): Int {
    claimed[index] = true
    return cursor(index)
  }

  /** Hands the pin of buffer [index] to the caller, who unpins it from now on. */
  fun claimPin(index: Int): Long {
    pinClaimed[index] = true
    return pin(index)
  }

  override fun close() {
    for (i in spec.buffers.indices) {
      if (!claimed[i]) {
        claimed[i] = true
        val cursor = cursor(i)
        if (cursor >= 0) {
          try {
            when (kind(i)) {
              LiveBufKind.LIVE_AUDIO -> native.releaseAudioCursor(ids[i], cursor)
              LiveBufKind.LIVE_TEXT -> native.releaseTextCursor(ids[i], cursor)
            }
          } catch (_: Throwable) {
            // A released buffer took its cursors with it.
          }
        }
      }
      if (!pinClaimed[i]) {
        pinClaimed[i] = true
        val pin = pin(i)
        if (pin != 0L) {
          try {
            native.unpinLive(pin)
          } catch (_: Throwable) {
          }
        }
      }
    }
  }
}

/** The one way a starter checks its buffers (both platforms share the C++ behind it). */
internal object LiveStart {
  /** The native side; tests replace it. */
  interface Native {
    fun acquire(codesId: Int, specs: LongArray, ids: Array<String>): LongArray
    fun releaseAudioCursor(bufferId: String, cursorId: Int)
    fun releaseTextCursor(bufferId: String, cursorId: Int)
    fun unpinLive(pin: Long)
  }

  private object Jni : Native {
    override fun acquire(codesId: Int, specs: LongArray, ids: Array<String>): LongArray =
      LiveStartNative.nativeAcquire(codesId, specs, ids)

    override fun unpinLive(pin: Long) {
      AudioBufferNative.nativeUnpinLive(pin)
    }

    override fun releaseAudioCursor(bufferId: String, cursorId: Int) {
      AudioBufferNative.nativeReleaseCursor(bufferId, cursorId)
    }

    override fun releaseTextCursor(bufferId: String, cursorId: Int) {
      TextBufferNative.nativeReleaseSegmentCursor(bufferId, cursorId)
    }
  }

  @Volatile
  internal var native: Native = Jni

  /** Builds the `userInfo` of a rejection; tests replace it (the RN map needs the native runtime). */
  @Volatile
  internal var newMap: () -> WritableMap = { Arguments.createMap() }

  /**
   * The `userInfo` of a failed buffer check: `bufferId`, `bufferRole` (`input`, `output`,
   * `auxiliary`) and `bufferKind` (`liveAudio`, `liveText`, ...); null when [e] names no buffer.
   */
  fun userInfoOf(e: NativeCodedException): WritableMap? {
    val role = e.bufferRole ?: return null
    return newMap().apply {
      putString("bufferId", e.bufferId ?: "")
      putString("bufferRole", role)
      putString("bufferKind", e.bufferKind ?: "")
    }
  }

  /**
   * Checks the buffers [ids] (one per [spec] buffer) and opens their cursors and pins, in one
   * native call. [sampleRates] holds the expected rate per buffer (0 = any), [startUs] the start
   * position per buffer in microseconds (negative or NaN = none).
   * @throws NativeCodedException with the module's code when a buffer does not qualify.
   */
  fun acquire(
    spec: LiveStartSpec,
    ids: Array<String>,
    sampleRates: IntArray? = null,
    startUs: DoubleArray? = null,
  ): LiveStartLease {
    require(ids.size == spec.buffers.size) { "one id per buffer" }
    val impl = native
    val result = impl.acquire(spec.codesId, spec.pack(sampleRates, startUs), ids)
    // The lease exists before any check that can throw: a refused result still gives back
    // every cursor it carries.
    val lease = LiveStartLease(spec, ids, result, impl)
    if (result.size != ids.size * LiveStartSpec.RESULT_STRIDE) {
      lease.close()
      throw IllegalStateException("malformed start result")
    }
    return lease
  }
}

/**
 * Runs [block] with the lease of a start whose buffers qualify, and closes the lease after it
 * (cursors not claimed by then are released). A buffer that does not qualify rejects [this]
 * with its code and message and the buffer in `userInfo` ([LiveStart.userInfoOf]); [block] does
 * not run.
 */
internal inline fun Promise.withLiveStart(
  spec: LiveStartSpec,
  ids: Array<String>,
  sampleRates: IntArray? = null,
  startUs: DoubleArray? = null,
  block: (LiveStartLease) -> Unit,
) {
  val lease =
    try {
      LiveStart.acquire(spec, ids, sampleRates, startUs)
    } catch (e: NativeCodedException) {
      rejectCoded(this, e)
      return
    }
  try {
    block(lease)
  } finally {
    lease.close()
  }
}

/**
 * Rejects [promise] with the coded native failure [e]: its code and message, and the buffer it
 * names in `userInfo` (`bufferId`, `bufferRole`, `bufferKind`, [LiveStart.userInfoOf]), so a start
 * and an offline run report a failed buffer check the same way on both platforms. A failure that
 * names no buffer is a plain rejection (a provider failure carries its provider).
 */
internal fun rejectCoded(promise: Promise, e: NativeCodedException) {
  val userInfo = LiveStart.userInfoOf(e)
  if (userInfo != null) {
    promise.reject(e.code, e.message, e, userInfo)
  } else {
    ProviderErrors.reject(promise, e.code, e.message ?: e.code, e)
  }
}
