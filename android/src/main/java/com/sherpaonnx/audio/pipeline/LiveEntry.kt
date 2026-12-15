package com.sherpaonnx.audio.pipeline

import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.WritableMap
import java.util.concurrent.CopyOnWriteArrayList
import java.util.concurrent.atomic.AtomicReference

/**
 * Thin handle over shared C++ PaLiveEntry (no Kotlin ring/spool SoT).
 * Event coalescing and listener fan-out stay in Kotlin; PCM lives in C++.
 */
class LiveEntry(
  val bufferId: String,
  val sampleRate: Int,
  val channelCount: Int = 1,
  windowSeconds: Double = 8.0,
  persistence: PersistenceConfig? = null,
  appendEventConfig: LiveAppendEventConfig = LiveAppendEventConfig(),
  onFramesAppended: ((LiveFramesAppendedEvent) -> Unit)? = null,
  isTemporarySpool: Boolean = false,
) {
  enum class AppendResult {
    APPENDED,
    BUFFER_FINALIZED,
  }

  /** GONE: the id is no longer a live buffer (released, or moved into an offline buffer). */
  enum class State { RECORDING, FINISHED, GONE }

  val kind: String = "livePcmBuffer"

  private val windowCapacity: Int =
    (windowSeconds * sampleRate).toInt().coerceAtLeast(sampleRate)

  @Suppress("UNUSED_PARAMETER")
  private val persistenceUnused = persistence

  var isTemporarySpool: Boolean = isTemporarySpool
    private set
  @Volatile
  private var appendEventsEnabled: Boolean = appendEventConfig.enabled

  @Volatile
  private var appendEventsMinIntervalMs: Int = appendEventConfig.minIntervalMs.coerceAtLeast(0)

  private val onFramesAppendedListener = AtomicReference(onFramesAppended)
  private val appendListeners = CopyOnWriteArrayList<(LiveFramesAppendedEvent) -> Unit>()

  private val pendingLock = Any()
  private var pendingFrameCount: Int = 0
  private var pendingOrigin: LiveAppendOrigin? = null
  private var pendingOriginsMixed: Boolean = false
  private var lastFlushMs: Long = 0L

  val state: State
    get() =
      when (AudioBufferNative.nativeLiveState(bufferId)) {
        1 -> State.FINISHED
        0 -> State.RECORDING
        else -> State.GONE
      }

  val totalSamplesWritten: Long
    get() = AudioBufferNative.nativeLiveTotalSamples(bufferId).coerceAtLeast(0)

  val numSamples: Long
    get() = totalSamplesWritten

  val hasActiveSpool: Boolean
    get() = AudioBufferNative.nativeLiveHasActiveSpool(bufferId)

  /** A write to the spool failed (full disk, ...): see `spoolFailed` in the info. */
  val spoolFailed: Boolean
    get() = AudioBufferNative.nativeLiveSpoolFailed(bufferId)

  val spoolPath: String?
    get() = AudioBufferNative.nativeLiveSpoolPath(bufferId)

  val spoolFilePath: String?
    get() = spoolPath

  fun toWritableMap(): WritableMap {
    val map = Arguments.createMap()
    map.putString("bufferId", bufferId)
    map.putString("kind", "livePcmBuffer")
    map.putString("state", if (state == State.FINISHED) "finished" else "recording")
    map.putInt("sampleRate", sampleRate)
    map.putInt("channelCount", channelCount)
    // As iOS and the docs: the ring window while recording, the session after finalize.
    val inWindow = AudioBufferNative.nativeLiveNumSamples(bufferId).coerceAtLeast(0)
    map.putDouble("numSamples", inWindow.toDouble())
    map.putDouble(
      "durationUs",
      if (sampleRate > 0) (inWindow * 1_000_000L / sampleRate).toDouble() else 0.0,
    )
    map.putDouble("totalSamplesWritten", totalSamplesWritten.toDouble())
    map.putDouble("ringEvictedSamples", AudioBufferNative.nativeLiveRingEvictedSamples(bufferId).coerceAtLeast(0).toDouble())
    map.putBoolean("hasActiveSpool", hasActiveSpool)
    map.putBoolean("spoolFailed", spoolFailed)
    return map
  }

  /** The result of an append and the samples (at the buffer's rate) it put into the buffer. */
  class AppendOutcome(val result: AppendResult, val written: Int)

  /**
   * [backpressure]: wait until the slowest cursor (a player, a pipeline) has room for the
   * samples in the ring, as the C++ entry does for every producer that asks for it (file ingest
   * with backpressure 'block'). [abortFlagAddr] (a native cancel flag, or 0) ends that wait;
   * a cancelled append answers BUFFER_FINALIZED, so the caller stops feeding. Use
   * [tryAppendSamplesCounted] to learn how much of an append that ended early still went in.
   */
  fun tryAppendSamples(
    samples: FloatArray,
    inputSampleRate: Int = sampleRate,
    origin: LiveAppendOrigin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.APPEND),
    backpressure: Boolean = false,
    abortFlagAddr: Long = 0L,
  ): AppendResult =
    tryAppendSamplesCounted(samples, inputSampleRate, origin, backpressure, abortFlagAddr).result

  /**
   * As [tryAppendSamples], with the samples that went in. An append longer than the ring is
   * written in ring-sized parts: one that ends early (cancel, finalize, release between two
   * parts) keeps the parts already written, and they get their frames-appended event too.
   */
  fun tryAppendSamplesCounted(
    samples: FloatArray,
    inputSampleRate: Int = sampleRate,
    origin: LiveAppendOrigin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.APPEND),
    backpressure: Boolean = false,
    abortFlagAddr: Long = 0L,
  ): AppendOutcome {
    if (state != State.RECORDING) return AppendOutcome(AppendResult.BUFFER_FINALIZED, 0)
    // bit 0: the append went through; the rest: the samples (at the buffer's rate, after a
    // resample) this call put in, exact also for an append that ended early and with
    // concurrent producers.
    val packed =
      if (backpressure) {
        AudioBufferNative.nativeAppendSamplesToLiveWaiting(
          bufferId, samples, inputSampleRate, abortFlagAddr,
        )
      } else {
        AudioBufferNative.nativeAppendSamplesToLive(bufferId, samples, inputSampleRate)
      }
    return AppendOutcome(appendResult(packed), dispatchCountedAppend(packed, origin))
  }

  /** Append Int16 PCM without a Kotlin FloatArray convert (C ÷32768). */
  fun tryAppendInt16Samples(
    samples: ShortArray,
    inputSampleRate: Int = sampleRate,
    origin: LiveAppendOrigin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.APPEND),
  ): AppendResult {
    if (state != State.RECORDING) return AppendResult.BUFFER_FINALIZED
    if (samples.isEmpty()) return AppendResult.APPENDED
    val packed = AudioBufferNative.nativeAppendInt16SamplesToLive(bufferId, samples, inputSampleRate)
    dispatchCountedAppend(packed, origin)
    return appendResult(packed)
  }

  private fun appendResult(packed: Long): AppendResult =
    if ((packed and 1L) != 0L) AppendResult.APPENDED else AppendResult.BUFFER_FINALIZED

  private fun dispatchCountedAppend(packed: Long, origin: LiveAppendOrigin): Int {
    val written = (packed ushr 1).coerceAtMost(Int.MAX_VALUE.toLong()).toInt()
    if (written > 0) dispatchFramesAppended(written, origin)
    return written
  }

  fun appendSamples(
    samples: FloatArray,
    inputSampleRate: Int = sampleRate,
    origin: LiveAppendOrigin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.APPEND),
  ) {
    val result = tryAppendSamples(samples, inputSampleRate, origin)
    check(result == AppendResult.APPENDED) { "Cannot append to finalized LiveBuffer" }
  }

  fun enableSpool(config: PersistenceConfig, temporary: Boolean = false) {
    check(state != State.FINISHED) { "Cannot enable spool on finalized buffer" }
    AudioBufferNative.nativeEnableSpool(bufferId, config.filePath, temporary)
    isTemporarySpool = temporary
  }

  /**
   * An event the C++ entry sent (JS append, offline append, live video tap): already
   * coalesced there; handed to the same listeners as the Kotlin appends' events.
   */
  internal fun dispatchNativeFramesAppended(event: LiveFramesAppendedEvent) {
    if (event.frameCount <= 0) return
    onFramesAppendedListener.get()?.invoke(event)
    for (listener in appendListeners) {
      listener.invoke(event)
    }
  }

  fun setOnFramesAppendedListener(listener: ((LiveFramesAppendedEvent) -> Unit)?) {
    onFramesAppendedListener.set(listener)
  }

  fun addAppendListener(listener: (LiveFramesAppendedEvent) -> Unit) {
    appendListeners.add(listener)
  }

  fun removeAppendListener(listener: (LiveFramesAppendedEvent) -> Unit) {
    appendListeners.remove(listener)
  }

  fun flushFramesAppendedEvents() {
    flushPendingFramesAppendedEvent()
  }

  fun finalize_() {
    flushPendingFramesAppendedEvent()
    AudioBufferNative.nativeFinalizeLive(bufferId)
  }

  fun finalizeRecording() = finalize_()

  fun snapshotRing(): FloatArray {
    val total = totalSamplesWritten.toInt().coerceAtLeast(0)
    if (total == 0) return FloatArray(0)
    // Cap materialize to a reasonable window; C ring may be smaller.
    val max = minOf(total, sampleRate * 120)
    return AudioBufferNative.nativeReadLiveSlice(bufferId, 0, max) ?: FloatArray(0)
  }

  fun getSamplesSlice(startFrame: Int, frameCount: Int): FloatArray =
    AudioBufferNative.nativeReadLiveSlice(bufferId, startFrame, frameCount) ?: FloatArray(0)

  fun detachSpoolForTransfer() {
    // C transfer owns spool detach; mirror flag for Kotlin callers.
  }

  /** @throws PipelineAudioException `AUDIO_BUFFER_INVALIDATED` when the buffer was moved or released. */
  fun createCursorHandle(): Int {
    val id = AudioBufferNative.nativeCreateCursor(bufferId)
    if (id < 0) {
      throw PipelineAudioException(
        PipelineAudioErrorCodes.BUFFER_INVALIDATED,
        "Live buffer was moved or released: $bufferId",
      )
    }
    return id
  }

  fun drainCursor(cursorId: Int, maxSamples: Int): FloatArray =
    AudioBufferNative.nativeDrainCursor(bufferId, cursorId, maxSamples) ?: FloatArray(0)

  /**
   * Drain into [out] at [outOffset]; returns samples written (no new FloatArray).
   * @throws PipelineAudioException `AUDIO_CURSOR_LAG_EXCEEDED` when the cursor fell behind the retained data.
   */
  fun drainCursorInto(
    cursorId: Int,
    out: FloatArray,
    outOffset: Int,
    maxSamples: Int,
  ): Int {
    if (maxSamples <= 0 || outOffset < 0 || outOffset >= out.size) return 0
    return AudioBufferNative.nativeDrainCursorInto(
      bufferId,
      cursorId,
      out,
      outOffset,
      maxSamples,
    )
  }

  fun peekCursor(cursorId: Int, maxSamples: Int): FloatArray =
    AudioBufferNative.nativePeekCursor(bufferId, cursorId, maxSamples) ?: FloatArray(0)

  fun releaseCursor(cursorId: Int) {
    AudioBufferNative.nativeReleaseCursor(bufferId, cursorId)
  }

  fun seekCursor(cursorId: Int, absolutePos: Long) {
    AudioBufferNative.nativeSeekCursor(bufferId, cursorId, absolutePos)
  }

  fun oldestAvailablePos(): Long =
    if (totalSamplesWritten > windowCapacity) totalSamplesWritten - windowCapacity else 0L

  fun activeCursorCount(): Int = AudioBufferNative.nativeLiveActiveCursorCount(bufferId)

  data class DebugIndexSnapshot(
    val bufferId: String,
    val state: State,
    val written: Long,
    val capacity: Int,
    val oldestInRing: Long,
    val used: Int,
    val hasSpool: Boolean,
  ) {
    override fun toString(): String =
      "bufferId=$bufferId state=$state written=$written capacity=$capacity " +
        "oldestInRing=$oldestInRing used=$used hasSpool=$hasSpool"
  }

  fun debugIndexSnapshot(): DebugIndexSnapshot {
    val written = totalSamplesWritten
    val capacity = windowCapacity
    val oldestInRing = if (written > capacity) written - capacity else 0L
    val used = minOf(written, capacity.toLong()).toInt()
    return DebugIndexSnapshot(
      bufferId = bufferId,
      state = state,
      written = written,
      capacity = capacity,
      oldestInRing = oldestInRing,
      used = used,
      hasSpool = hasActiveSpool,
    )
  }

  fun releaseResources() {
    flushPendingFramesAppendedEvent()
    AudioBufferNative.nativeRelease(bufferId)
  }

  private fun dispatchFramesAppended(appendedCount: Int, origin: LiveAppendOrigin) {
    if (!appendEventsEnabled && appendListeners.isEmpty() && onFramesAppendedListener.get() == null) {
      return
    }
    synchronized(pendingLock) {
      if (pendingFrameCount == 0) {
        pendingOrigin = origin
        pendingOriginsMixed = false
      } else if (pendingOrigin != null && pendingOrigin != origin) {
        pendingOriginsMixed = true
      }
      pendingFrameCount += appendedCount
    }
    val now = System.currentTimeMillis()
    val interval = appendEventsMinIntervalMs
    if (interval <= 0 || now - lastFlushMs >= interval) {
      flushPendingFramesAppendedEvent()
    }
  }

  private fun flushPendingFramesAppendedEvent() {
    val event: LiveFramesAppendedEvent?
    synchronized(pendingLock) {
      if (pendingFrameCount <= 0) return
      event =
        if (pendingOriginsMixed || pendingOrigin == null) {
          LiveFramesAppendedEvent.mixed(
            liveBufferId = bufferId,
            sampleRate = sampleRate,
            frameCount = pendingFrameCount,
            totalSamplesWritten = totalSamplesWritten,
          )
        } else {
          LiveFramesAppendedEvent.fromOrigin(
            liveBufferId = bufferId,
            origin = pendingOrigin!!,
            sampleRate = sampleRate,
            frameCount = pendingFrameCount,
            totalSamplesWritten = totalSamplesWritten,
          )
        }
      pendingFrameCount = 0
      pendingOrigin = null
      pendingOriginsMixed = false
      lastFlushMs = System.currentTimeMillis()
    }
    if (event != null) {
      onFramesAppendedListener.get()?.invoke(event)
      for (listener in appendListeners) {
        listener.invoke(event)
      }
    }
  }

  companion object {
    fun wrap(bufferId: String): LiveEntry? {
      if (!AudioBufferNative.nativeIsLive(bufferId)) return null
      val sr = AudioBufferNative.nativeLiveSampleRate(bufferId)
      if (sr <= 0) return null
      return LiveEntry(bufferId, sr, 1)
    }
  }
}
