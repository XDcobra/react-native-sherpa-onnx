package com.sherpaonnx.video.preview

import android.view.Surface

internal object VideoPreviewNative {
  init {
    System.loadLibrary("sherpaonnx")
  }

  external fun nativeCreatePlayer(bufferId: String, optionsJson: String): HashMap<String, Any>?

  external fun nativeCommand(playerId: String, command: String, arg: String): HashMap<String, Any>?

  /** The result arrives through [VideoPreviewService.onSeekSettled] under [requestId]. */
  external fun nativeSeek(
    playerId: String,
    /** µs. */
    positionUs: Double,
    mode: String,
    relative: Boolean,
    requestId: String,
  ): HashMap<String, Any>?

  /** `stepFrame` (arg "1" / "-1") or `seekToLiveEdge`, settled like [nativeSeek]. */
  external fun nativeSeekCommand(
    playerId: String,
    command: String,
    arg: String,
    requestId: String,
  ): HashMap<String, Any>?

  external fun nativeSetVolume(playerId: String, volume: Float)

  external fun nativeSetMuted(playerId: String, muted: Boolean)

  external fun nativeSetLoop(playerId: String, loop: Boolean)

  /** Frames shown on the surface since it was last attached. */
  external fun nativeFramesSinceAttach(playerId: String): Long

  /** The size of the picture the preview shows (the canvas), `[width, height]`, or null. */
  external fun nativeVideoSize(playerId: String): IntArray?
  /**
   * E5: the composition the preview plays. `segments` is `[fromUs, toUs, blankUs]` per
   * segment, `overlayNumbers` `[fromUs, toUs, x, y, w, h, opacity]` per overlay,
   * `audio` is `track`, `none` or `mix`.
   */
  external fun nativeSetComposition(
    playerId: String,
    segments: DoubleArray,
    overlayNumbers: DoubleArray,
    overlayPaths: Array<String>,
    audio: String,
    /** E23: canvas and one look per segment, as `exportVideo`'s `framing` (null = none). */
    framing: DoubleArray?,
    /** E23: `canvas.background.color` as written (parsed natively; null = black). */
    canvasColor: String?,
    /** E24: sources, segment sources and layers as one JSON object (`VideoExportComposition`). */
    compositionJson: String?,
  ): HashMap<String, Any>?

  external fun nativeSnapshot(playerId: String): String

  external fun nativeCaptureFrame(playerId: String, compareTo: String): String

  external fun nativeRelease(playerId: String): Boolean

  external fun nativeAttachSurface(playerId: String, surface: Surface, refreshHz: Double)

  external fun nativeDetachSurface(playerId: String)

  external fun nativeSetRefreshRate(playerId: String, hz: Double)

  external fun nativeBindAudioTrack(playerId: String, track: VideoPreviewAudioTrack)

  external fun nativeAppLifecycle(background: Boolean)
}
