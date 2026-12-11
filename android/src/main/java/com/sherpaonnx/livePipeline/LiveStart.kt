package com.sherpaonnx.livePipeline

import com.facebook.react.bridge.Promise
import com.sherpaonnx.SherpaOnnxNativeLoader
import com.sherpaonnx.audio.pipeline.AudioBufferNative
import com.sherpaonnx.errors.NativeCodedException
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
  /** [com.sherpaonnx.errors.StartCodesId] of this buffer's codes; -1 = the start's table. */
  val codesId: Int = -1,
  /** Expected channel count; 0 accepts any. */
  val channels: Int = 0,
)

/**
 * The buffers of one starter, built once per feature. Its codes come from the C++ table of
 * [codesId]; no code string lives in Kotlin.
 */
internal class LiveStartSpec(val codesId: Int, vararg buffers: LiveBufferSpec) {
  val buffers: List<LiveBufferSpec> = buffers.toList()

  /** The packed rows (`LiveStartWire.h`); [sampleRates] holds the expected rate per buffer (0 = any). */
  fun pack(sampleRates: IntArray?): IntArray {
    require(sampleRates == null || sampleRates.size == buffers.size) {
      "one sample rate per buffer"
    }
    val out = IntArray(buffers.size * SPEC_STRIDE)
    buffers.forEachIndexed { i, b ->
      val row = i * SPEC_STRIDE
      out[row] = b.kind
      out[row + 1] = b.role
      out[row + 2] = b.need
      out[row + 3] = sampleRates?.get(i) ?: 0
      out[row + 4] = b.channels
      out[row + 5] = (if (b.openCursor) FLAG_CURSOR else 0) or (if (b.optional) FLAG_OPTIONAL else 0)
      out[row + 6] = b.codesId
    }
    return out
  }

  companion object {
    const val SPEC_STRIDE: Int = 7
    const val RESULT_STRIDE: Int = 2
    const val FLAG_CURSOR: Int = 1
    const val FLAG_OPTIONAL: Int = 2
  }
}

/** JNI of the one start crossing (`cpp/jni/livestart/sherpa-onnx-livestart-jni.cpp`). */
internal object LiveStartNative {
  init {
    SherpaOnnxNativeLoader.ensureLoaded()
  }

  /**
   * Checks every buffer and opens the requested cursors in one call. Returns one row of
   * [LiveStartSpec.RESULT_STRIDE] ints per buffer (cursor id or -1, audio sample rate); the
   * cursors belong to the caller.
   * @throws NativeCodedException with the module's code when a buffer does not qualify.
   */
  @JvmStatic external fun nativeAcquire(codesId: Int, specs: IntArray, ids: Array<String>): IntArray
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
  private val result: IntArray,
  private val native: LiveStart.Native,
) : AutoCloseable {
  private val claimed = BooleanArray(spec.buffers.size)

  /** The cursor of buffer [index] (-1 when none), still owned by the lease. */
  fun cursor(index: Int): Int = result.getOrElse(index * LiveStartSpec.RESULT_STRIDE) { -1 }

  /** The sample rate of audio buffer [index] (0 for other kinds). */
  fun sampleRate(index: Int): Int = result[index * LiveStartSpec.RESULT_STRIDE + 1]

  /** Hands the cursor of buffer [index] to the caller, who releases it from now on. */
  fun claimCursor(index: Int): Int {
    claimed[index] = true
    return cursor(index)
  }

  override fun close() {
    for (i in spec.buffers.indices) {
      if (claimed[i]) continue
      claimed[i] = true
      val cursor = cursor(i)
      if (cursor < 0) continue
      try {
        when (spec.buffers[i].kind) {
          LiveBufKind.LIVE_AUDIO -> native.releaseAudioCursor(ids[i], cursor)
          LiveBufKind.LIVE_TEXT -> native.releaseTextCursor(ids[i], cursor)
        }
      } catch (_: Throwable) {
        // A released buffer took its cursors with it.
      }
    }
  }
}

/** The one way a starter checks its buffers (both platforms share the C++ behind it). */
internal object LiveStart {
  /** The native side; tests replace it. */
  interface Native {
    fun acquire(codesId: Int, specs: IntArray, ids: Array<String>): IntArray
    fun releaseAudioCursor(bufferId: String, cursorId: Int)
    fun releaseTextCursor(bufferId: String, cursorId: Int)
  }

  private object Jni : Native {
    override fun acquire(codesId: Int, specs: IntArray, ids: Array<String>): IntArray =
      LiveStartNative.nativeAcquire(codesId, specs, ids)

    override fun releaseAudioCursor(bufferId: String, cursorId: Int) {
      AudioBufferNative.nativeReleaseCursor(bufferId, cursorId)
    }

    override fun releaseTextCursor(bufferId: String, cursorId: Int) {
      TextBufferNative.nativeReleaseSegmentCursor(bufferId, cursorId)
    }
  }

  @Volatile
  internal var native: Native = Jni

  /**
   * Checks the buffers [ids] (one per [spec] buffer) and opens their cursors, in one native
   * call. [sampleRates] holds the expected rate per buffer (0 = any).
   * @throws NativeCodedException with the module's code when a buffer does not qualify.
   */
  fun acquire(spec: LiveStartSpec, ids: Array<String>, sampleRates: IntArray? = null): LiveStartLease {
    require(ids.size == spec.buffers.size) { "one id per buffer" }
    val impl = native
    val result = impl.acquire(spec.codesId, spec.pack(sampleRates), ids)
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
 * with its code and message; [block] does not run.
 */
internal inline fun Promise.withLiveStart(
  spec: LiveStartSpec,
  ids: Array<String>,
  sampleRates: IntArray? = null,
  block: (LiveStartLease) -> Unit,
) {
  val lease =
    try {
      LiveStart.acquire(spec, ids, sampleRates)
    } catch (e: NativeCodedException) {
      reject(e.code, e.message, e)
      return
    }
  try {
    block(lease)
  } finally {
    lease.close()
  }
}
