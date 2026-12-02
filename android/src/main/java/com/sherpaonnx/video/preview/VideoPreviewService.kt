package com.sherpaonnx.video.preview

import android.content.Context
import android.media.AudioManager
import android.util.Log
import android.view.Surface
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.LifecycleEventListener
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.audio.session.PaAudioSessionCoordinator
import com.sherpaonnx.video.VideoBufferService
import org.json.JSONArray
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
    val raw = VideoPreviewNative.nativeCreate(bufferId, json) ?: emptyMap()
    val err = raw["errorCode"] as? String
    if (!err.isNullOrEmpty()) {
      return errorMap(err, raw["message"] as? String ?: err)
    }
    val playerId = raw["playerId"] as? String ?: ""
    if (raw["audioPlayable"] == "true") {
      val sr = (raw["audioSampleRate"] as? String)?.toIntOrNull() ?: 48000
      val ch = (raw["audioChannels"] as? String)?.toIntOrNull() ?: 2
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
      ) ?: emptyMap()
    val err = raw["errorCode"] as? String
    if (!err.isNullOrEmpty()) {
      return errorMap(err, raw["message"] as? String ?: err)
    }
    if (raw["audioPlayable"] == "true" && !audioTracks.containsKey(playerId)) {
      val sr = (raw["audioSampleRate"] as? String)?.toIntOrNull() ?: 48000
      val ch = (raw["audioChannels"] as? String)?.toIntOrNull() ?: 2
      val track = VideoPreviewAudioTrack(playerId, sr, ch)
      audioTracks[playerId] = track
      VideoPreviewNative.nativeBindAudioTrack(playerId, track)
    }
    return snapshotFromRaw(raw)
  }

  fun command(playerId: String, command: String, arg: String = ""): WritableMap {
    val raw = VideoPreviewNative.nativeCommand(playerId, command, arg) ?: emptyMap()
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
  ) {
    pendingSeeks[requestId] = promise
    val raw = VideoPreviewNative.nativeSeek(playerId, positionUs, mode, relative, requestId)
    rejectIfRefused(requestId, raw)
  }

  /** `stepFrame` / `seekToLiveEdge`: settled like [seek]. */
  fun seekCommand(playerId: String, command: String, arg: String, requestId: String, promise: Promise) {
    pendingSeeks[requestId] = promise
    val raw = VideoPreviewNative.nativeSeekCommand(playerId, command, arg, requestId)
    rejectIfRefused(requestId, raw)
  }

  private fun rejectIfRefused(requestId: String, raw: Map<String, Any>?) {
    val err = raw?.get("errorCode") as? String ?: if (raw == null) "VIDEO_PREVIEW_INVALID_STATE" else null
    if (err.isNullOrEmpty()) return
    pendingSeeks.remove(requestId)?.reject(err, raw?.get("message") as? String ?: err)
  }

  /** Called by the native player (any thread) when the seek of [requestId] ended. */
  @JvmStatic
  fun onSeekSettled(
    requestId: String,
    status: String,
    requestedUs: Long,
    actualUs: Long,
    errorCode: String,
    message: String,
  ) {
    val promise = pendingSeeks.remove(requestId) ?: return
    if (errorCode.isNotEmpty()) {
      promise.reject(errorCode, message.ifEmpty { errorCode })
      return
    }
    val map = Arguments.createMap()
    map.putString("status", status)
    // µs, as the events and the status (and iOS).
    map.putDouble("requestedUs", requestedUs.toDouble())
    map.putDouble("actualUs", actualUs.toDouble())
    promise.resolve(map)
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
    if (!err.isNullOrEmpty()) return errorMap(err, raw["message"] as? String ?: err)
    val json = raw["snapshotJson"] as? String
    if (!json.isNullOrEmpty()) return jsonToMap(json)
    val map = Arguments.createMap()
    map.putString("playerId", raw["playerId"] as? String ?: "")
    map.putString("bufferId", raw["bufferId"] as? String ?: "")
    return map
  }

  private fun errorMap(code: String, message: String): WritableMap {
    val map = Arguments.createMap()
    map.putString("errorCode", code)
    map.putString("message", message)
    return map
  }

  fun jsonToMap(json: String): WritableMap {
    val map = Arguments.createMap()
    return try {
      putJson(map, JSONObject(json))
      map
    } catch (e: Exception) {
      map.putString("errorCode", "VIDEO_PREVIEW_INVALID_STATE")
      map.putString("message", e.message ?: json)
      map
    }
  }

  private fun putJson(map: com.facebook.react.bridge.WritableMap, obj: JSONObject): com.facebook.react.bridge.WritableMap {
    val keys = obj.keys()
    while (keys.hasNext()) {
      val k = keys.next()
      when (val v = obj.get(k)) {
        JSONObject.NULL -> map.putNull(k)
        is Boolean -> map.putBoolean(k, v)
        is Int -> map.putInt(k, v)
        is Long -> map.putDouble(k, v.toDouble())
        is Double -> map.putDouble(k, v)
        is JSONObject -> {
          val child = Arguments.createMap()
          putJson(child, v)
          map.putMap(k, child)
        }
        is JSONArray -> map.putArray(k, toArray(v))
        else -> map.putString(k, v.toString())
      }
    }
    return map
  }

  /** Arrays (renderer decoders, thumbnail frames) stay arrays for JS. */
  private fun toArray(arr: JSONArray): com.facebook.react.bridge.WritableArray {
    val out = Arguments.createArray()
    for (i in 0 until arr.length()) {
      when (val v = arr.get(i)) {
        JSONObject.NULL -> out.pushNull()
        is Boolean -> out.pushBoolean(v)
        is Int -> out.pushInt(v)
        is Long -> out.pushDouble(v.toDouble())
        is Double -> out.pushDouble(v)
        is JSONObject -> {
          val child = Arguments.createMap()
          putJson(child, v)
          out.pushMap(child)
        }
        is JSONArray -> out.pushArray(toArray(v))
        else -> out.pushString(v.toString())
      }
    }
    return out
  }
}
