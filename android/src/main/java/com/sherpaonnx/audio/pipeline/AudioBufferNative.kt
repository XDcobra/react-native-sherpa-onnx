package com.sherpaonnx.audio.pipeline

/**
 * JNI facade for shared C++ AudioRegistry (Pa* offline/live SoT).
 * Loaded via [com.sherpaonnx.SherpaOnnxNativeLoader].
 */
internal object AudioBufferNative {
  @JvmStatic external fun nativeInit(cacheDir: String, totalRamBytes: Long)

  /** mmap threshold in bytes for file-origin (true) or heap-origin (false) buffers. */
  @JvmStatic external fun nativeThresholdBytes(fileOrigin: Boolean): Long

  @JvmStatic
  external fun nativeCreateOfflineFromSamples(
    samples: FloatArray,
    sampleRate: Int,
    channelCount: Int,
  ): String?

  @JvmStatic external fun nativeCreateEmptyOffline(sampleRate: Int, channelCount: Int): String?

  /**
   * The preflight of an offline feature run (common/OfflineRunCodes.h) with the module's [runId]
   * ([OfflineRun]): the audio input (kind, existence and range, not empty), then an audio output
   * that must be an empty in-memory buffer when [outRequireInMemory], then an offline segment output
   * ([segmentOutBufferId]) that must exist and hold no segments (`SEGMENT_INVALID_STATE`). An empty
   * id skips that buffer. Throws [com.sherpaonnx.errors.NativeCodedException] with the module's code.
   */
  @JvmStatic
  external fun nativePreflightOfflineRun(
    runId: Int,
    audioInBufferId: String,
    startSample: Int,
    endSampleExclusive: Int,
    audioOutBufferId: String,
    outRequireInMemory: Boolean,
    segmentOutBufferId: String,
  )

  /** Routes the C++ live entries' framesAppended events to [onNativeFramesAppended]. */
  @JvmStatic external fun nativeInstallFramesAppendedSink()

  /**
   * Called by C++ for appends no Kotlin LiveEntry made (JS append, offline append, the
   * live video tap). Enum values in the C++ order (PaLiveAppendKind, PaLiveIngressSource,
   * PaLivePipelineWriter).
   */
  @JvmStatic
  fun onNativeFramesAppended(
    bufferId: String,
    sampleRate: Int,
    appendKind: Int,
    ingressSource: Int,
    pipelineWriter: Int,
    frameCount: Int,
    totalSamplesWritten: Long,
  ) {
    val kind = LiveAudioAppendKind.values().getOrElse(appendKind) { LiveAudioAppendKind.MIXED }
    val event = LiveFramesAppendedEvent(
      liveBufferId = bufferId,
      appendKind = kind,
      ingressSource =
        if (kind == LiveAudioAppendKind.INGRESS) LiveAudioIngressSource.values().getOrNull(ingressSource) else null,
      pipelineWriter =
        if (kind == LiveAudioAppendKind.PIPELINE) LiveAudioPipelineWriter.values().getOrNull(pipelineWriter) else null,
      sampleRate = sampleRate,
      frameCount = frameCount,
      totalSamplesWritten = totalSamplesWritten,
    )
    PipelineAudioRegistry.dispatchNativeFramesAppended(event)
  }

  @JvmStatic
  external fun nativeCreateLive(
    sampleRate: Int,
    channelCount: Int,
    windowSec: Double,
    spoolPath: String?,
    /** Delete the spool file on release (a path the SDK chose). */
    temporarySpool: Boolean,
    /** 0: keep the whole session; > 0: keep at least the newest seconds. */
    spoolMaxSeconds: Double,
    emitEvents: Boolean,
    minIntervalMs: Int,
  ): String?

  @JvmStatic
  /**
   * Float append via JNI Critical (no Region + heap vector). Answers as
   * [nativeAppendSamplesToLiveWaiting] does.
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #3 / D-A1).
   */
  external fun nativeAppendSamplesToLive(
    bufferId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): Long

  /**
   * Float append from a producer that waits for room behind the slowest cursor (backpressure
   * 'block', e.g. a file ingest). Copies [samples] first: it can block, so no array stays pinned.
   * [abortFlagAddr]: a native cancel flag (`NativeCancel.lease`) that ends the wait, or 0.
   * Answers `(samples put into the buffer shl 1) or (1 when the append went through)`: bit 0 is
   * false when the buffer is finalized, released or moved, or when the flag was set, and the
   * count is this call's exact one, also for an append that ended early.
   */
  @JvmStatic
  external fun nativeAppendSamplesToLiveWaiting(
    bufferId: String,
    samples: FloatArray,
    sampleRate: Int,
    abortFlagAddr: Long,
  ): Long

  /**
   * Int16 append via JNI Critical; C converts ÷32768 (no Kotlin FloatArray).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (B — Int16 Critical JNI).
   */
  @JvmStatic
  external fun nativeAppendInt16SamplesToLive(
    bufferId: String,
    samples: ShortArray,
    sampleRate: Int,
  ): Boolean

  @JvmStatic external fun nativeFinalizeLive(bufferId: String): Boolean
  @JvmStatic external fun nativeRelease(bufferId: String): Boolean

  /**
   * The three offline reads throw [PipelineAudioException] `AUDIO_BUFFER_SOURCE_MODIFIED` when
   * the caller's file the buffer maps was changed in place.
   */
  @JvmStatic external fun nativeReadAllOfflineSamples(bufferId: String): FloatArray?

  @JvmStatic
  external fun nativeReadOfflineSlice(bufferId: String, start: Int, count: Int): FloatArray?

  /** True when the caller's file this offline buffer maps was changed in place. */
  @JvmStatic external fun nativeOfflineSourceModified(bufferId: String): Boolean

  /** Copy offline samples into [out] at [outOffset]; returns samples written. */
  @JvmStatic
  external fun nativeReadOfflineInto(
    bufferId: String,
    start: Int,
    out: FloatArray,
    outOffset: Int,
    maxSamples: Int,
  ): Int

  @JvmStatic
  external fun nativeReadLiveSlice(bufferId: String, start: Int, count: Int): FloatArray?

  @JvmStatic external fun nativeOfflineNumSamples(bufferId: String): Int
  @JvmStatic external fun nativeOfflineSampleRate(bufferId: String): Int
  @JvmStatic external fun nativeOfflineChannelCount(bufferId: String): Int
  @JvmStatic external fun nativeOfflineStorageKind(bufferId: String): String?
  @JvmStatic external fun nativeOfflineFilePath(bufferId: String): String?
  @JvmStatic external fun nativeIsOffline(bufferId: String): Boolean
  @JvmStatic external fun nativeIsLive(bufferId: String): Boolean
  @JvmStatic external fun nativeIsInvalidatedLive(bufferId: String): Boolean

  @JvmStatic
  external fun nativeCreateOfflineFromF32File(
    path: String,
    sampleRate: Int,
    channelCount: Int,
  ): String?

  @JvmStatic
  external fun nativeAdoptIfEmpty(
    bufferId: String,
    samples: FloatArray,
    producerSampleRate: Int,
  ): Boolean

  /** Move source offline PCM into empty target (C SoT); erases source id. */
  @JvmStatic
  external fun nativePopulateOfflineIfEmpty(targetBufferId: String, sourceBufferId: String): Boolean

  @JvmStatic external fun nativeUpgradeToMmap(bufferId: String)

  /**
   * Moves a finalized live buffer into a new offline buffer at `targetRate` (`<= 0`: the live
   * rate): the shared C++ move, which resamples first and invalidates the live id only on
   * success. Returns `[bufferId, errorCode, errorMessage]`; `bufferId` is empty on failure
   * and the live buffer is untouched.
   */
  @JvmStatic
  external fun nativeMoveLiveToOffline(liveBufferId: String, targetRate: Int): Array<String>?

  /**
   * One PCM copy clone (same SR/channels).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
   */
  /** `{bufferId, "", ""}` on success, `{"", errorCode, errorMessage}` on failure. */
  @JvmStatic external fun nativeCloneOffline(sourceBufferId: String): Array<String>?

  /**
   * Frames `[startFrame, endFrame)` (`endFrame < 0`: to the end) into a new offline buffer at
   * `targetRate` (`<= 0`: same rate); band-limited resample with FFmpeg.
   * Returns `[bufferId, errorCode, errorMessage]`; `bufferId` is empty on failure.
   */
  @JvmStatic
  external fun nativeCreateOfflineFromOfflineRange(
    sourceBufferId: String,
    startFrame: Long,
    endFrame: Long,
    targetRate: Int,
  ): Array<String>

  /**
   * New offline buffer with `mix - gain * part` (same SR/channels; shorter source padded with
   * silence). Returns `[bufferId, errorCode, errorMessage]`; bufferId is empty on failure.
   */
  @JvmStatic
  external fun nativeCreateOfflineFromDifference(
    mixBufferId: String,
    partBufferId: String,
    gain: Float,
  ): Array<String>?

  /**
   * Chunked offline→live append from floatPtr (no full FloatArray materialize).
   * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
   */
  @JvmStatic
  external fun nativeAppendOfflineToLive(liveBufferId: String, offlineBufferId: String): Boolean

  @JvmStatic external fun nativeCreateCursor(liveBufferId: String): Int

  @JvmStatic
  external fun nativeDrainCursor(liveBufferId: String, cursorId: Int, maxSamples: Int): FloatArray?

  /**
   * Drain live cursor into [out] at [outOffset]; returns samples written.
   * @throws PipelineAudioException `AUDIO_CURSOR_LAG_EXCEEDED` when the cursor fell behind the retained data.
   */
  @JvmStatic
  external fun nativeDrainCursorInto(
    liveBufferId: String,
    cursorId: Int,
    out: FloatArray,
    outOffset: Int,
    maxSamples: Int,
  ): Int

  /**
   * One atomic look at a live cursor: -1 when the buffer is gone (released or moved) or the cursor
   * is unknown, 0 when more may come, 1 when the recording is finished and the cursor read all of it.
   */
  @JvmStatic external fun nativeLiveCursorAtEnd(liveBufferId: String, cursorId: Int): Int

  /**
   * Holds a live buffer's native entry beyond its id: 0 when the buffer is gone, else a handle that
   * needs exactly one [nativeUnpinLive]. The entry (and its storage) stays valid while pinned, so a
   * reader can still finish a recording after the app released the id.
   */
  @JvmStatic external fun nativePinLive(liveBufferId: String): Long
  @JvmStatic external fun nativeUnpinLive(handle: Long)

  /** [nativeDrainCursorInto] through a pinned entry. */
  @JvmStatic
  external fun nativePinnedDrainCursorInto(
    handle: Long,
    cursorId: Int,
    out: FloatArray,
    outOffset: Int,
    maxSamples: Int,
  ): Int

  /**
   * A reader's look at its pinned live input after a drain (pipeline workers and the PCM player):
   * 1 when the recording is finished and the cursor read all of it, 0 while more may come (a
   * finished recording is read to its end after its id is released), -1 when the id was released
   * or moved while it was still recording. Reads the pinned entry only (no id lookup).
   */
  @JvmStatic
  external fun nativePinnedInputAtEnd(handle: Long, cursorId: Int): Int

  /**
   * A worker's live input without a cursor, through a pinned entry: 1 when the recording is
   * finished (final: the pinned entry keeps its samples after the id goes), 0 while it records
   * under its id, -1 when the id was released before it finished.
   */
  @JvmStatic
  external fun nativePinnedLiveInputState(handle: Long): Int

  /** [nativeReadLiveSlice] through a pinned entry (still readable after its id was released). */
  @JvmStatic
  external fun nativePinnedReadLiveSlice(handle: Long, startFrame: Int, frameCount: Int): FloatArray?

  /** [nativeReleaseCursor] through a pinned entry (also when the id is already gone). */
  @JvmStatic external fun nativePinnedReleaseCursor(handle: Long, cursorId: Int)

  @JvmStatic
  external fun nativePeekCursor(liveBufferId: String, cursorId: Int, maxSamples: Int): FloatArray?

  @JvmStatic external fun nativeReleaseCursor(liveBufferId: String, cursorId: Int)
  @JvmStatic external fun nativeSeekCursor(liveBufferId: String, cursorId: Int, absolutePos: Long)
  @JvmStatic external fun nativeLiveSampleRate(liveBufferId: String): Int
  @JvmStatic external fun nativeLiveTotalSamples(liveBufferId: String): Long
  /** Samples a read sees: the ring window while recording, the session after finalize. */
  @JvmStatic external fun nativeLiveNumSamples(liveBufferId: String): Long
  @JvmStatic external fun nativeLiveRingEvictedSamples(liveBufferId: String): Long
  @JvmStatic external fun nativeLiveState(liveBufferId: String): Int
  @JvmStatic external fun nativeLiveHasActiveSpool(liveBufferId: String): Boolean

  /**
   * Call before opening a caller's file for a write that truncates it: a file an offline
   * buffer maps is unlinked, so the write goes to a new file and the buffer keeps the old one.
   * Returns 0 (nothing to do), 1 (unlinked) or 2 (mapped and not unlinkable: do not write).
   */
  @JvmStatic external fun nativePrepareForOverwrite(path: String): Int

  /** A write to the spool failed: the file does not hold the whole recording. */
  @JvmStatic external fun nativeLiveSpoolFailed(liveBufferId: String): Boolean
  @JvmStatic external fun nativeLiveSpoolPath(liveBufferId: String): String?
  @JvmStatic external fun nativeLiveActiveCursorCount(liveBufferId: String): Int
  @JvmStatic external fun nativeEnableSpool(liveBufferId: String, path: String, temporary: Boolean)
}
