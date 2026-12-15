package com.sherpaonnx.text.pipeline

/**
 * JNI facade for shared C++ TextRegistry (Txt* offline/live SoT).
 */
internal object TextBufferNative {
  @JvmStatic external fun nativeInit(cacheDir: String)

  /**
   * Installs (true) or removes (false) the native callback that delivers `pipelineLiveTextPartial`
   * to [com.sherpaonnx.textbuffer.LiveTextPartialDelivery.emitFromNative].
   */
  @JvmStatic external fun nativeSetPartialEmitter(enabled: Boolean)

  /**
   * The JS payload of `pipelineLiveTextSegmentAppended` (a plain map, built by the shared C++
   * builder; null when it cannot be built).
   */
  @JvmStatic
  external fun nativeBuildSegmentAppendedPayload(
    liveBufferId: String,
    source: String,
    segmentIndex: Int,
    utf16Length: Int,
    totalSegments: Int,
  ): java.util.HashMap<String, Any?>?

  @JvmStatic external fun nativeCreateEmptyOffline(): String?

  @JvmStatic
  external fun nativeCreateOfflineFromText(
    text: String,
    lang: String,
    emotion: String,
    event: String,
  ): String?

  @JvmStatic
  external fun nativeCreateLive(
    windowMaxChars: Int,
    maxSegments: Int,
    emitPartial: Boolean,
    partialMinIntervalMs: Long,
    spoolMode: String,
    spoolPath: String?,
    spoolTemporary: Boolean,
    spoolThresholdBytes: Long,
  ): String?

  /** Seed a live buffer from offline SoT without materializing full text in Kotlin. */
  @JvmStatic
  external fun nativeCreateLiveFromOffline(
    offlineBufferId: String,
    windowMaxChars: Int,
    maxSegments: Int,
    emitPartial: Boolean,
    partialMinIntervalMs: Long,
    spoolMode: String,
    spoolPath: String?,
    spoolTemporary: Boolean,
  ): String?

  @JvmStatic external fun nativeWritePartial(liveId: String, text: String)

  @JvmStatic external fun nativeAppendText(liveId: String, text: String)

  @JvmStatic
  external fun nativeCommitSegment(
    liveId: String,
    text: String,
    tokens: Array<String>?,
    timestampsUs: LongArray?,
    source: String,
    metaJson: String?,
    startTimeUs: Long,
  ): Int

  @JvmStatic external fun nativeSnapshotText(liveId: String): String?

  @JvmStatic external fun nativeLiveRevision(liveId: String): Int
  @JvmStatic external fun nativeLivePartialUtf16Length(liveId: String): Int

  @JvmStatic external fun nativeCreateSegmentCursor(liveId: String): Int

  @JvmStatic
  external fun nativeDrainSegments(liveId: String, cursorId: Int, maxCount: Int): String?

  @JvmStatic
  external fun nativeGetSegments(liveId: String, startIndex: Int, maxCount: Int): String?

  @JvmStatic external fun nativeReleaseSegmentCursor(liveId: String, cursorId: Int): Boolean

  @JvmStatic external fun nativeFinalizeLive(liveId: String)
  @JvmStatic external fun nativeRelease(bufferId: String): Boolean
  @JvmStatic external fun nativeReadOfflineText(bufferId: String): String?

  @JvmStatic
  external fun nativeReadOfflineTextSlice(bufferId: String, utf16Start: Int, maxUtf16: Int): String?

  @JvmStatic
  external fun nativeSnapshotTextSlice(liveId: String, utf16Start: Int, maxUtf16: Int): String?

  @JvmStatic
  external fun nativePopulateIfEmpty(
    bufferId: String,
    text: String,
    tokens: Array<String>?,
    timestampsUs: LongArray?,
    durationsUs: LongArray?,
    lang: String,
    emotion: String,
    event: String,
    spatialSpansJson: String?,
  ): Boolean

  @JvmStatic
  external fun nativeOfflineTokensSlice(bufferId: String, start: Int, maxCount: Int): String?

  @JvmStatic
  external fun nativeOfflineTimestampsSlice(bufferId: String, start: Int, maxCount: Int): String?

  @JvmStatic
  external fun nativeOfflineDurationsSlice(bufferId: String, start: Int, maxCount: Int): String?

  @JvmStatic
  external fun nativeOfflineSpatialSpansSlice(bufferId: String, start: Int, maxCount: Int): String?

  @JvmStatic external fun nativeOfflineTokenCount(bufferId: String): Int

  @JvmStatic external fun nativeOfflineTimestampCount(bufferId: String): Int

  @JvmStatic external fun nativeOfflineDurationCount(bufferId: String): Int

  @JvmStatic external fun nativeOfflineSpatialSpanCount(bufferId: String): Int

  @JvmStatic external fun nativeOfflineLang(bufferId: String): String?

  @JvmStatic external fun nativeOfflineEmotion(bufferId: String): String?

  @JvmStatic external fun nativeOfflineEvent(bufferId: String): String?

  @JvmStatic external fun nativeCreateOfflineFromLive(liveId: String, mode: String): String?
  @JvmStatic external fun nativeLiveSnapshot(liveId: String): String?
  @JvmStatic external fun nativeIsOffline(bufferId: String): Boolean
  @JvmStatic external fun nativeIsLive(bufferId: String): Boolean
  @JvmStatic external fun nativeOfflineUtf16Length(bufferId: String): Int
  @JvmStatic external fun nativeLiveState(liveId: String): Int
  /** The spooling mode the native create took: 0 off, 1 auto, 2 on; -1 for an unknown id. */
  @JvmStatic external fun nativeLiveSpoolingMode(liveId: String): Int
  @JvmStatic external fun nativeLiveTotalChars(liveId: String): Long
  @JvmStatic external fun nativeLiveSegmentCount(liveId: String): Int
  @JvmStatic external fun nativeOfflinePopulated(bufferId: String): Boolean
}
