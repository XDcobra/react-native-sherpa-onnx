package com.sherpaonnx.video

internal object VideoBufferNative {
  init {
    System.loadLibrary("sherpaonnx")
  }

  external fun nativeInit(cacheDir: String, totalRamBytes: Long, debug: Boolean)

  external fun nativeConfigureDecoderBudget(cpu: Int, display: Int)

  external fun nativeConfigureCodecs(
    videoDecode: String?,
    videoDisplay: String?,
    videoEncode: String?,
    imageDecode: String?,
    imageEncode: String?,
    hwDec: Int,
    hwDisp: Int,
    hwEnc: Int,
    swDec: Int,
    swEnc: Int,
    img: Int,
  ): String?

  external fun nativeGetCodecInfo(): String?

  external fun nativeRegisterVideoCodec(
    name: String,
    codec: String,
    encoder: Boolean,
    hardware: Boolean,
    minW: Int,
    minH: Int,
    maxW: Int,
    maxH: Int,
    alignW: Int,
    alignH: Int,
    maxBlocks: Long,
    blockW: Int,
    blockH: Int,
    maxInstances: Int,
    fps1080: Double,
    profiles: IntArray,
    hdrEditing: Boolean,
    hlgEditing: Boolean,
  )

  /**
   * Applies an Android trim level (`sdkInt` is `Build.VERSION.SDK_INT`, the
   * mapping depends on it); returns [critical, cacheBefore, cacheAfter,
   * videoBuffers, sessionsDropped, idleDecodersClosed, budgetUsed, budgetLimit].
   */
  external fun nativeOnTrimMemory(level: Int, sdkInt: Int): LongArray?

  external fun nativeCreateOfflineFromFile(path: String): HashMap<String, Any>?

  external fun nativeCreateLive(
    ringMs: Double,
    retentionMode: Int,
    retentionMs: Double,
    path: String?,
  ): HashMap<String, Any>?

  external fun nativeGetInfo(bufferId: String): HashMap<String, Any>?

  external fun nativeRelease(bufferId: String): Boolean

  external fun nativeFinalizeLive(bufferId: String): HashMap<String, Any>?

  external fun nativeIngestFile(
    liveBufferId: String,
    path: String,
    realtime: Boolean,
    includeAudio: Boolean,
  ): HashMap<String, Any>?

  external fun nativeStartLiveAudioTap(
    videoBufferId: String,
    liveAudioBufferId: String,
    targetRate: Int,
  ): HashMap<String, Any>?

  external fun nativeStopLiveAudioTap(videoBufferId: String): Boolean

  external fun nativeCreateImageFromVideo(
    bufferId: String,
    sampling: Int,
    uniform: Int,
    fps: Double,
    maxSide: Int,
    timesUs: LongArray?,
    cancelFlagAddr: Long,
    progress: Any?,
  ): HashMap<String, Any>?

  external fun nativeKeyframeTimes(
    bufferId: String,
    fromUs: Long,
    toUs: Long,
    maxCount: Int,
  ): ArrayList<Long>?

  external fun nativeExtractAudioFromVideo(
    bufferId: String,
    startUs: Long,
    endUs: Long,
    targetRate: Int,
    outPath: String?,
    cancelFlagAddr: Long,
    progress: Any?,
  ): HashMap<String, Any>?

  external fun nativeExportVideo(
    bufferId: String,
    outPath: String,
    resultKind: String,
    resultPath: String,
    format: String,
    codec: String,
    bitrate: Int,
    fromUs: Long,
    toUs: Long,
    maxSide: Int,
    cancelFlagAddr: Long,
    progress: VideoExportProgress?,
    decodePolicy: String?,
    encodePolicy: String?,
    /** `track` | `none` | `buffer` */
    audioSource: String,
    audioBufferId: String?,
    /** `[from0, to0, from1, to1, …]` in µs, output order; null = fromUs/toUs. */
    segments: LongArray?,
    overlayPaths: Array<String>?,
    /** `[from, to]` per overlay, µs on the output timeline. */
    overlayTimes: LongArray?,
    /** `[x, y, w, h, opacity]` per overlay, fractions of the frame. */
    overlayRects: DoubleArray?,
    /** Text tracks: one entry per track in the first five arrays. */
    textCodecs: Array<String>?,
    textLanguages: Array<String>?,
    textTitles: Array<String>?,
    textDefaults: BooleanArray?,
    textCueCounts: IntArray?,
    /** `[from, to]` per cue, all tracks in order, µs on the output timeline. */
    textCueTimes: LongArray?,
    textCueTexts: Array<String>?,
    /** E26 burned-in texts as one JSON array (`VideoExportTexts`); null = none. */
    textsJson: String?,
    /** E23 canvas and per-segment framing, see `framing` of `exportVideo` (null = none). */
    framing: DoubleArray?,
    /** E23 `canvas.background.color` as written (parsed natively; null = black). */
    canvasColor: String?,
    /** E24 sources, segment sources and layers as one JSON object (`VideoExportComposition`). */
    compositionJson: String?,
  ): HashMap<String, Any>?

  /** exportVideoFrame (G5): a composited still into a new image buffer. */
  external fun nativeRenderVideoFrame(
    bufferId: String,
    ptsUs: Long,
    fromUs: Long,
    toUs: Long,
    maxSide: Int,
    decodePolicy: String?,
    /** `[from, to, blank]` per segment in µs, output order; null = fromUs/toUs. */
    segments: LongArray?,
    overlayPaths: Array<String>?,
    overlayTimes: LongArray?,
    overlayRects: DoubleArray?,
    textsJson: String?,
    framing: DoubleArray?,
    canvasColor: String?,
    compositionJson: String?,
  ): HashMap<String, Any>?

  /** getHdrExportSupport (E25): `{ hlg, pq, dolbyVision, encoder, reason }`, JSON. */
  external fun nativeGetHdrExportSupport(): String

  /** getMaxConcurrentVideoDecoders (E24): the decoder budget for a stream, JSON. */
  external fun nativeGetMaxConcurrentVideoDecoders(
    codec: String,
    width: Int,
    height: Int,
    fps: Double,
  ): String

  /** getExportOutputSize (E23): `{ width, height }` or `{ errorCode, errorMessage }`. */
  external fun nativeGetExportOutputSize(
    bufferId: String,
    maxSide: Int,
    framing: DoubleArray?,
    canvasColor: String?,
  ): HashMap<String, Any>?

  /** renderVideoThumbnails (G6): the composition's frames at `timesUs`, small; JSON result. */
  external fun nativeRenderVideoThumbnails(
    bufferId: String,
    timesUs: LongArray,
    fromUs: Long,
    toUs: Long,
    maxSide: Int,
    decodePolicy: String?,
    /** `[from, to, blank]` per segment in µs, output order; null = fromUs/toUs. */
    segments: LongArray?,
    framing: DoubleArray?,
    canvasColor: String?,
    compositionJson: String?,
  ): HashMap<String, Any>?

  external fun nativeSetDecodePolicy(bufferId: String, policy: String?)

  external fun nativeProbeVideoFile(path: String, durationOnly: Boolean): HashMap<String, Any>?
}
