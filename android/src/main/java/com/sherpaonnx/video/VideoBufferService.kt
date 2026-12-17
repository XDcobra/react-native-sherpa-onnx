package com.sherpaonnx.video

import android.app.ActivityManager
import android.content.Context
import android.os.Build
import android.util.Log
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import java.io.File
import org.json.JSONObject

internal object VideoBufferService {
  private const val TAG = "SherpaOnnx:video"
  @Volatile private var initialized = false
  @Volatile private var reactContext: ReactApplicationContext? = null

  fun ensureInitialized(context: Context) {
    if (context is ReactApplicationContext) {
      reactContext = context
    }
    if (initialized) return
    synchronized(this) {
      if (context is ReactApplicationContext) {
        reactContext = context
      }
      if (initialized) return
      val cacheDir = File(context.cacheDir, "sherpa-video").apply { mkdirs() }
      val am = context.getSystemService(Context.ACTIVITY_SERVICE) as? ActivityManager
      val memInfo = ActivityManager.MemoryInfo()
      am?.getMemoryInfo(memInfo)
      val totalRam = memInfo.totalMem.takeIf { it > 0 } ?: (6L * 1024 * 1024 * 1024)
      val debug = 0 != (context.applicationInfo.flags and android.content.pm.ApplicationInfo.FLAG_DEBUGGABLE)
      VideoBufferNative.nativeInit(cacheDir.absolutePath, totalRam, debug)
      for (e in VideoCodecCatalog.listVideoCodecs()) {
        val codec = when {
          e.mime.equals("video/hevc", ignoreCase = true) -> "hevc"
          e.mime.equals("video/x-vnd.on2.vp9", ignoreCase = true) -> "vp9"
          else -> "h264"
        }
        VideoBufferNative.nativeRegisterVideoCodec(
          e.name, codec, e.encoder, e.hardware,
          e.minW, e.minH, e.maxW, e.maxH, e.alignW, e.alignH,
          e.maxBlocks, e.blockW, e.blockH, e.maxInstances, e.fps1080, e.profiles,
          e.hdrEditing,
          e.hlgEditing,
        )
      }
      if (debug) {
        VideoCodecCatalog.dumpAll()
      }
      initialized = true
      Log.i(TAG, "VideoBufferService initialized cacheDir=${cacheDir.absolutePath}")
    }
  }

  fun createOfflineFromFile(path: String, decodePolicy: String? = null): Map<String, Any>? {
    val map = VideoBufferNative.nativeCreateOfflineFromFile(path)
    val id = map?.get("bufferId") as? String
    if (!decodePolicy.isNullOrEmpty() && !id.isNullOrEmpty()) {
      VideoBufferNative.nativeSetDecodePolicy(id, decodePolicy)
    }
    return map
  }

  fun createLive(
    ringMs: Long,
    retentionMode: Int,
    retentionMs: Double,
    path: String?,
    decodePolicy: String? = null,
  ): Map<String, Any>? {
    val map = VideoBufferNative.nativeCreateLive(ringMs.toDouble(), retentionMode, retentionMs, path)
    val id = map?.get("bufferId") as? String
    if (!decodePolicy.isNullOrEmpty() && !id.isNullOrEmpty()) {
      VideoBufferNative.nativeSetDecodePolicy(id, decodePolicy)
    }
    return map
  }

  fun getInfo(bufferId: String): Map<String, Any>? =
    VideoBufferNative.nativeGetInfo(bufferId)

  fun release(bufferId: String): Boolean = VideoBufferNative.nativeRelease(bufferId)

  fun finalizeLive(bufferId: String): Map<String, Any>? =
    VideoBufferNative.nativeFinalizeLive(bufferId)

  fun ingestFile(
    liveId: String,
    path: String,
    realtime: Boolean,
    includeAudio: Boolean = true,
  ): Map<String, Any>? =
    VideoBufferNative.nativeIngestFile(liveId, path, realtime, includeAudio)

  fun startLiveAudioTap(videoId: String, audioId: String, targetRate: Int): Map<String, Any>? =
    VideoBufferNative.nativeStartLiveAudioTap(videoId, audioId, targetRate)

  fun stopLiveAudioTap(videoId: String): Boolean =
    VideoBufferNative.nativeStopLiveAudioTap(videoId)

  fun createImageFromVideo(
    bufferId: String,
    sampling: Int,
    uniform: Int,
    fps: Double,
    maxSide: Int,
    timesUs: LongArray? = null,
    cancelFlagAddr: Long = 0L,
    progress: Any? = null,
  ): Map<String, Any>? =
    VideoBufferNative.nativeCreateImageFromVideo(
      bufferId, sampling, uniform, fps, maxSide, timesUs, cancelFlagAddr, progress
    )

  fun keyframeTimes(bufferId: String, fromUs: Long, toUs: Long, maxCount: Int): List<Long> =
    VideoBufferNative.nativeKeyframeTimes(bufferId, fromUs, toUs, maxCount) ?: emptyList()

  fun configureDecoderBudget(cpu: Int, display: Int) {
    VideoBufferNative.nativeConfigureDecoderBudget(cpu, display)
  }

  fun configureCodecs(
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
  ): String? =
    VideoBufferNative.nativeConfigureCodecs(
      videoDecode, videoDisplay, videoEncode, imageDecode, imageEncode,
      hwDec, hwDisp, hwEnc, swDec, swEnc, img,
    )

  fun codecInfoJson(): String? = VideoBufferNative.nativeGetCodecInfo()

  fun extractAudioFromVideo(
    bufferId: String,
    startUs: Long,
    endUs: Long,
    targetRate: Int,
    outPath: String?,
    cancelFlagAddr: Long,
    progress: Any?,
  ): Map<String, Any>? =
    VideoBufferNative.nativeExtractAudioFromVideo(
      bufferId, startUs, endUs, targetRate, outPath, cancelFlagAddr, progress
    )

  fun exportVideo(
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
    decodePolicy: String? = null,
    encodePolicy: String? = null,
    audioSource: String = "track",
    audioBufferId: String? = null,
    segments: LongArray? = null,
    overlayPaths: Array<String>? = null,
    overlayTimes: LongArray? = null,
    overlayRects: DoubleArray? = null,
    textTracks: VideoExportTextTracks? = null,
    textsJson: String? = null,
    framing: DoubleArray? = null,
    canvasColor: String? = null,
    compositionJson: String? = null,
  ): Map<String, Any>? =
    VideoBufferNative.nativeExportVideo(
      bufferId, outPath, resultKind, resultPath, format, codec, bitrate, fromUs, toUs, maxSide,
      cancelFlagAddr, progress, decodePolicy, encodePolicy, audioSource,
      audioBufferId, segments, overlayPaths, overlayTimes, overlayRects,
      textTracks?.codecs, textTracks?.languages, textTracks?.titles,
      textTracks?.defaults, textTracks?.cueCounts, textTracks?.cueTimes,
      textTracks?.cueTexts,
      textsJson,
      framing,
      canvasColor,
      compositionJson,
    )

  fun probeVideoFile(path: String, durationOnly: Boolean): Map<String, Any>? =
    VideoBufferNative.nativeProbeVideoFile(path, durationOnly)

  /**
   * Called from JNI on a media thread. Marshals onto the JS queue.
   */
  @JvmStatic
  fun emitNative(eventName: String, type: String, bufferId: String, json: String) {
    val ctx = reactContext ?: return
    val safeType = type
    val safeId = bufferId
    val safeJson = json
    val emit = Runnable {
      if (!ctx.hasActiveReactInstance()) {
        Log.w(TAG, "emit $eventName skip: no active RN instance")
        return@Runnable
      }
      try {
        // Bridgeless: WritableNativeMap.putString on the JS queue UAF'd
        // folly::dynamic (tombstone 13:45:43, S2.4 slotFreed). Emit one
        // JSON string instead — JS already accepts string or {payload}.
        val wrapped =
          JSONObject()
            .put("type", safeType)
            .put("playerId", safeId)
            .put("liveBufferId", safeId)
            .put("payload", safeJson)
            .toString()
        Log.i(
          TAG,
          "emit $eventName type=$safeType id=$safeId payloadBytes=${safeJson.length}"
        )
        ctx.getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
          .emit(eventName, wrapped)
      } catch (t: Throwable) {
        Log.w(TAG, "emit $eventName failed: ${t.message}")
      }
    }
    if (ctx.hasActiveReactInstance()) {
      ctx.runOnJSQueueThread(emit)
    }
  }

  /**
   * Applies an Android trim level to the video buffers (called by the
   * module-level `MemoryPressureMonitor`). Returns the native report, or null
   * when the video core was never initialised and nothing was dropped.
   */
  fun onTrimMemory(level: Int): LongArray? {
    if (!initialized) return null
    return VideoBufferNative.nativeOnTrimMemory(level, Build.VERSION.SDK_INT)
  }
}
