package com.sherpaonnx.video.preview

import android.content.Context
import android.media.AudioManager
import android.util.Log
import android.view.Surface
import com.facebook.react.bridge.LifecycleEventListener
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.session.PaAudioSessionCoordinator
import com.sherpaonnx.bridge.JniWritables
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.video.VideoBufferService
import com.sherpaonnx.segment.pipeline.JsonToReactUtils
import org.json.JSONObject
import java.util.concurrent.ConcurrentHashMap

internal object VideoPreviewService : LifecycleEventListener {
  private const val TAG = "SherpaOnnx:video.preview"
  private val audioTracks = ConcurrentHashMap<String, VideoPreviewAudioTrack>()
  @Volatile private var reactContext: ReactApplicationContext? = null
  @Volatile private var focusRemove: (() -> Unit)? = null
  @Volatile private var lifecycleInstalled = false

  fun ensure(context: Context) {
    VideoBufferService.ensureInitialized(context)
    if (context is ReactApplicationContext) {
      reactContext = context
      if (!lifecycleInstalled) {
        context.addLifecycleEventListener(this)
        lifecycleInstalled = true
      }
    }
    if (focusRemove == null) {
      focusRemove = PaAudioSessionCoordinator.addFocusListener { change ->
        val reason = when (change) {
          AudioManager.AUDIOFOCUS_LOSS, AudioManager.AUDIOFOCUS_LOSS_TRANSIENT -> "focusLoss"
          else -> null
        }
        if (reason != null) {
          for (id in audioTracks.keys) {
            VideoPreviewNative.nativeCommand(id, "audioInterrupted", reason)
          }
        } else if (change == AudioManager.AUDIOFOCUS_LOSS_TRANSIENT_CAN_DUCK) {
          for (t in audioTracks.values) t.setDuck(0.2f)
        } else if (change == AudioManager.AUDIOFOCUS_GAIN) {
          for (t in audioTracks.values) t.setDuck(1f)
        }
      }
    }
  }

  fun create(bufferId: String, options: ReadableMap?): WritableMap {
    val json = optionsToJson(options)
    val raw = VideoPreviewNative.nativeCreatePlayer(bufferId, json)
      ?: throw NativeCodedException("VIDEO_PREVIEW_INVALID_STATE", "No native preview result")
    val err = raw["errorCode"] as? String
    if (!err.isNullOrEmpty()) {
      return JniWritables.soValueMap(raw, "VIDEO_PREVIEW_INVALID_STATE")
    }
    val playerId = raw["playerId"] as? String ?: ""
    if (raw["audioPlayable"] == true) {
      val sr = (raw["audioSampleRate"] as? Number)?.toInt() ?: 48000
      val ch = (raw["audioChannels"] as? Number)?.toInt() ?: 2
      val track = VideoPreviewAudioTrack(playerId, sr, ch)
      audioTracks[playerId] = track
      VideoPreviewNative.nativeBindAudioTrack(playerId, track)
    }
    return snapshotFromRaw(raw)
  }

  /**
   * E5: the composition the preview plays (the same description as `exportVideo`). The overlay
   * images are decoded during this call, so their paths only need to stay valid until it returns.
   * Opens the audio output when the composition has sound and the clip had no playable track.
   */
  fun setComposition(
    playerId: String,
    segments: DoubleArray,
    overlayNumbers: DoubleArray,
    overlayPaths: Array<String>,
    audio: String,
    framing: DoubleArray? = null,
    canvasColor: String? = null,
    compositionJson: String? = null,
  ): WritableMap {
    val raw =
      VideoPreviewNative.nativeSetComposition(
        playerId, segments, overlayNumbers, overlayPaths, audio, framing, canvasColor,
        compositionJson,
      )
      ?: throw NativeCodedException("VIDEO_PREVIEW_INVALID_STATE", "No native preview result")
    val err = raw["errorCode"] as? String
    if (!err.isNullOrEmpty()) {
      return JniWritables.soValueMap(raw, "VIDEO_PREVIEW_INVALID_STATE")
    }
    if (raw["audioPlayable"] == true && !audioTracks.containsKey(playerId)) {
      val sr = (raw["audioSampleRate"] as? Number)?.toInt() ?: 48000
      val ch = (raw["audioChannels"] as? Number)?.toInt() ?: 2
      val track = VideoPreviewAudioTrack(playerId, sr, ch)
      audioTracks[playerId] = track
      VideoPreviewNative.nativeBindAudioTrack(playerId, track)
    }
    return snapshotFromRaw(raw)
  }

  fun command(playerId: String, command: String, arg: String = ""): WritableMap {
    val raw = VideoPreviewNative.nativeCommand(playerId, command, arg)
      ?: throw NativeCodedException("VIDEO_PREVIEW_INVALID_STATE", "No native preview result")
    return snapshotFromRaw(raw)
  }

  /**
   * Seek commands resolve when the seek ends (its frame is shown, a newer seek
   * replaced it, or the player went away), not when they are posted: the
   * promise waits here under its request id until [onSeekSettled].
   */
  private val pendingSeeks = ConcurrentHashMap<String, Promise>()

  fun seek(
    playerId: String,
    positionUs: Double,
    mode: String,
    relative: Boolean,
    requestId: String,
    promise: Promise,
  ) = postSeek(requestId, promise) {
    VideoPreviewNative.nativeSeek(playerId, positionUs, mode, relative, requestId)
  }

  /** `stepFrame` / `seekToLiveEdge`: settled like [seek]. */
  fun seekCommand(playerId: String, command: String, arg: String, requestId: String, promise: Promise) =
    postSeek(requestId, promise) {
      VideoPreviewNative.nativeSeekCommand(playerId, command, arg, requestId)
    }

  internal inline fun postSeek(requestId: String, promise: Promise, post: () -> Map<String, Any>?) {
    pendingSeeks[requestId] = promise
    try {
      val raw = post()
      val err = raw?.get("errorCode") as? String ?: if (raw == null) "VIDEO_PREVIEW_INVALID_STATE" else null
      if (!err.isNullOrEmpty() && pendingSeeks.remove(requestId, promise)) {
        promise.reject(err, raw?.get("message") as? String ?: err)
      }
    } catch (e: Throwable) {
      pendingSeeks.remove(requestId, promise)
      throw e
    }
  }

  /** Called by the native player (any thread) when the seek of [requestId] ended. */
  @JvmStatic
  fun onSeekSettled(requestId: String, result: HashMap<String, Any>?) {
    val promise = pendingSeeks.remove(requestId) ?: return
    if (result == null) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", "Missing native seek result")
      return
    }
    val errorCode = result["errorCode"] as? String
    if (!errorCode.isNullOrEmpty()) {
      val message = result["message"] as? String
      promise.reject(errorCode, message?.ifEmpty { errorCode } ?: errorCode)
      return
    }
    try {
      promise.resolve(JniWritables.soValueMap(result, "VIDEO_PREVIEW_INVALID_STATE"))
    } catch (e: NativeCodedException) {
      promise.reject(e.code, e.message, e)
    } catch (e: NativeOutOfMemoryException) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message ?: "Out of memory", e)
    }
  }

  fun setVolume(playerId: String, volume: Double) {
    VideoPreviewNative.nativeSetVolume(playerId, volume.toFloat())
  }

  fun setMuted(playerId: String, muted: Boolean) {
    VideoPreviewNative.nativeSetMuted(playerId, muted)
  }

  /** The size of the picture the preview shows (E23: the canvas), or null while unknown. */
  fun videoSize(playerId: String): IntArray? = VideoPreviewNative.nativeVideoSize(playerId)

  fun setLoop(playerId: String, loop: Boolean) {
    VideoPreviewNative.nativeSetLoop(playerId, loop)
  }

  fun snapshot(playerId: String): WritableMap {
    val json = VideoPreviewNative.nativeSnapshot(playerId)
    return jsonToMap(json)
  }

  /** G6: the compositor's last presented canvas into a new image buffer (JSON result). */
  fun captureFrame(playerId: String, compareTo: String): WritableMap {
    return jsonToMap(VideoPreviewNative.nativeCaptureFrame(playerId, compareTo))
  }

  fun release(playerId: String) {
    // The player first: its pump stops before the track goes, so it does not
    // write to a released track (which it would report as an output failure,
    // an audioUnavailable after the release).
    VideoPreviewNative.nativeRelease(playerId)
    audioTracks.remove(playerId)?.release()
  }

  fun attachSurface(playerId: String, surface: Surface, refreshHz: Double) {
    VideoPreviewNative.nativeAttachSurface(playerId, surface, refreshHz)
  }

  fun framesSinceAttach(playerId: String): Long = VideoPreviewNative.nativeFramesSinceAttach(playerId)

  fun detachSurface(playerId: String) {
    VideoPreviewNative.nativeDetachSurface(playerId)
  }

  fun setRefreshRate(playerId: String, hz: Double) {
    VideoPreviewNative.nativeSetRefreshRate(playerId, hz)
  }

  override fun onHostResume() {
    VideoPreviewNative.nativeAppLifecycle(false)
  }

  override fun onHostPause() {
    VideoPreviewNative.nativeAppLifecycle(true)
  }

  override fun onHostDestroy() {}

  private fun optionsToJson(options: ReadableMap?): String {
    if (options == null) return "{}"
    return try {
      JSONObject(options.toHashMap()).toString()
    } catch (e: Exception) {
      Log.w(TAG, "options json: ${e.message}")
      "{}"
    }
  }

  private fun snapshotFromRaw(raw: Map<String, Any>): WritableMap {
    val err = raw["errorCode"] as? String
    if (!err.isNullOrEmpty()) return JniWritables.soValueMap(raw, "VIDEO_PREVIEW_INVALID_STATE")
    val json = raw["snapshotJson"] as? String
    if (json.isNullOrEmpty()) {
      throw NativeCodedException("VIDEO_PREVIEW_INVALID_STATE", "Missing native preview snapshot")
    }
    return jsonToMap(json)
  }

  fun jsonToMap(json: String): WritableMap =
    try {
      JsonToReactUtils.jsonObjectToWritableMap(JSONObject(json))
    } catch (e: Exception) {
      throw NativeCodedException("VIDEO_PREVIEW_INVALID_STATE", e.message ?: json)
    }
}
