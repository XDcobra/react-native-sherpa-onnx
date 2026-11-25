package com.sherpaonnx.memory

import android.content.ComponentCallbacks2
import android.content.res.Configuration
import android.os.Build
import android.util.Log
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.video.VideoBufferService
import org.json.JSONObject

/**
 * Module-level `ComponentCallbacks2`: applies every trim level to the SDK's
 * video buffers (the one place that drops caches) and reports it to JS as the
 * `sherpaMemoryPressure` event. The payload is one JSON string, like the video
 * events, so no native map is built on a media thread.
 */
internal class MemoryPressureMonitor(
  private val context: ReactApplicationContext,
) : ComponentCallbacks2 {

  @Volatile private var installed = false

  fun install() {
    if (installed) return
    context.applicationContext.registerComponentCallbacks(this)
    installed = true
  }

  fun uninstall() {
    if (!installed) return
    installed = false
    try {
      context.applicationContext.unregisterComponentCallbacks(this)
    } catch (_: Exception) {
    }
  }

  override fun onTrimMemory(level: Int) {
    handle("trimMemory", level)
  }

  override fun onConfigurationChanged(newConfig: Configuration) {}

  @Deprecated("Deprecated in Java")
  override fun onLowMemory() {
    handle("lowMemory", ComponentCallbacks2.TRIM_MEMORY_COMPLETE)
  }

  private fun handle(source: String, platformLevel: Int) {
    val report = try {
      VideoBufferService.onTrimMemory(platformLevel)
    } catch (t: Throwable) {
      Log.w(TAG, "trim failed: ${t.message}")
      null
    }
    val json = buildPayload(source, platformLevel, report).toString()
    if (!context.hasActiveReactInstance()) return
    context.runOnJSQueueThread {
      try {
        if (!context.hasActiveReactInstance()) return@runOnJSQueueThread
        context
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
          .emit(EVENT_NAME, json)
      } catch (t: Throwable) {
        Log.w(TAG, "emit failed: ${t.message}")
      }
    }
  }

  companion object {
    private const val TAG = "SherpaOnnx:memory"
    const val EVENT_NAME = "sherpaMemoryPressure"

    /** `report` is the layout of `VideoBufferNative.nativeOnTrimMemory`; null when nothing was dropped. */
    internal fun buildPayload(source: String, platformLevel: Int, report: LongArray?): JSONObject {
      val out = JSONObject()
        .put("platform", "android")
        .put("source", source)
        .put("platformLevel", platformLevel)
        .put("sdkInt", Build.VERSION.SDK_INT)
        .put("timestampMs", System.currentTimeMillis())
      if (report != null && report.size >= 8) {
        out.put(
          "native",
          JSONObject()
            .put("critical", report[0] != 0L)
            .put("frameCacheBytesBefore", report[1])
            .put("frameCacheBytesAfter", report[2])
            .put("videoBuffers", report[3])
            .put("decodeSessionsDropped", report[4])
            .put("idleDecodersClosed", report[5] != 0L)
            .put("budgetUsedBytes", report[6])
            .put("budgetLimitBytes", report[7]),
        )
      }
      return out
    }
  }
}
