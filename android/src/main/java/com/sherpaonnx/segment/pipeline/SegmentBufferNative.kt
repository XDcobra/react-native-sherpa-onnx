package com.sherpaonnx.segment.pipeline

/**
 * JNI facade for shared C++ SegmentRegistry (Seg* offline/live SoT). The create, append,
 * finalize and live-to-offline calls throw `NativeCodedException` with the native SEGMENT_* code
 * (the callers turn it into a [SegmentPipelineException] with that code).
 */
internal object SegmentBufferNative {
  @JvmStatic external fun nativeInit(cacheDir: String)

  /**
   * The JS payload of `pipelineLiveSegmentAppended` for a committed segment (a plain map, built by
   * the shared C++ builder; null when it cannot be built).
   */
  @JvmStatic
  external fun nativeBuildAppendedPayload(
    segmentBufferId: String,
    segmentId: String,
    kind: String,
    segmentIndex: Int,
    totalSegments: Int,
    sourceAudioBufferId: String,
    startSample: Int,
    endSample: Int,
    sampleRate: Int,
    durationUs: Long,
    hasConfidence: Boolean,
    confidence: Double,
  ): java.util.HashMap<String, Any?>?

  @JvmStatic external fun nativeCreateEmptyOffline(sourceAudioBufferId: String?): String?

  @JvmStatic
  external fun nativeCreateLive(
    sourceAudioBufferId: String?,
    maxSegments: Int,
    spoolMode: String,
    spoolPath: String?,
    spoolTemporary: Boolean,
    spoolThresholdBytes: Long,
    emitSegmentAppended: Boolean,
    segmentEventMinIntervalMs: Long,
  ): String?

  @JvmStatic
  external fun nativeAppendSegment(
    liveId: String,
    kind: String,
    sourceAudioBufferId: String,
    startSample: Int,
    endSample: Int,
    sampleRate: Int,
    durationUs: Long,
    hasConfidence: Boolean,
    confidence: Double,
    payloadJson: String?,
    outIds: Array<String?>,
  )

  @JvmStatic external fun nativeFinalizeLive(liveId: String)
  @JvmStatic external fun nativeRelease(bufferId: String): Boolean
  @JvmStatic external fun nativeCreateOfflineFromLive(liveId: String, mode: String): String?
  @JvmStatic
  external fun nativePopulateOfflineFromLive(offlineId: String, liveId: String, mode: String)

  @JvmStatic external fun nativeIsLive(bufferId: String): Boolean
  @JvmStatic external fun nativeIsOffline(bufferId: String): Boolean
  @JvmStatic external fun nativeLiveSegmentCount(liveId: String): Int
  /** 0 = recording, 1 = finished, -1 = missing (shared `seg_live_input_state`). */
  @JvmStatic external fun nativeLiveState(liveId: String): Int
  /** The spooling mode the native create took: 0 off, 1 auto, 2 on; -1 for an unknown id. */
  @JvmStatic external fun nativeLiveSpoolingMode(liveId: String): Int
  @JvmStatic external fun nativeLiveTotalSegmentsWritten(liveId: String): Long
  @JvmStatic external fun nativeLiveSnapshotJson(liveId: String, mode: String): String?

  @JvmStatic external fun nativeOfflineSegmentCount(offlineId: String): Int
  /** JSON `{"segments":[...]}` for a bounded offline slice; null if missing. */
  @JvmStatic
  external fun nativeOfflineSegmentsSlice(offlineId: String, start: Int, maxCount: Int): String?
  /** JSON `{"segments":[...]}` for a bounded live window slice; null if missing. */
  @JvmStatic
  external fun nativeLiveSegmentsSlice(liveId: String, start: Int, maxCount: Int): String?
  @JvmStatic external fun nativePopulateOffline(offlineId: String, segmentsJson: String): Boolean

  @JvmStatic external fun nativeCreateSegmentCursor(liveId: String): Int
  /** JSON `{"startIndex":N,"segments":[...]}`; null on missing live buffer. */
  @JvmStatic external fun nativeDrainSegments(liveId: String, cursorId: Int, maxCount: Int): String?
  @JvmStatic external fun nativeReleaseSegmentCursor(liveId: String, cursorId: Int): Boolean
}
