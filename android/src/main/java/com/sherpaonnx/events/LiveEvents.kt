package com.sherpaonnx.events

import android.os.Handler
import android.os.Looper
import android.util.Log
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.bridge.JniWritables
import com.sherpaonnx.segment.pipeline.SegmentErrorCodes
import com.sherpaonnx.text.pipeline.TextBufferNative
import com.sherpaonnx.text.pipeline.TextErrorCodes
import com.sherpaonnx.text.pipeline.TextSegment

/**
 * The one Android emit step of the live text / segment events. The JS payload of each event is
 * built once in the shared C++ (common/events), arrives here as a plain map and is emitted
 * as it is: no field list lives in Kotlin.
 */
internal object LiveEvents {
  private const val TAG = "SherpaOnnx:events"
  private val mainHandler = Handler(Looper.getMainLooper())

  private fun emitter(context: ReactApplicationContext) =
    context.getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)

  /** Runs one emit; a failure is logged, not thrown (the JS bridge may be gone during teardown). */
  private inline fun guarded(eventName: String, block: () -> Unit) {
    try {
      block()
    } catch (e: Exception) {
      Log.w(TAG, "$eventName not emitted: ${e.message}")
    }
  }

  /** `pipelineLiveSegmentAppended` for a native-built payload. */
  fun emitSegmentAppended(context: ReactApplicationContext, payload: Map<*, *>) {
    guarded("pipelineLiveSegmentAppended") {
      emitter(context)
        .emit("pipelineLiveSegmentAppended", JniWritables.soValueMap(payload, SegmentErrorCodes.INTERNAL_ERROR))
    }
  }

  /** `pipelineLiveTextPartial` for a native-built payload. */
  fun emitTextPartial(context: ReactApplicationContext, payload: Map<*, *>) {
    guarded("pipelineLiveTextPartial") {
      emitter(context)
        .emit("pipelineLiveTextPartial", JniWritables.soValueMap(payload, TextErrorCodes.INTERNAL_ERROR))
    }
  }

  /**
   * `pipelineLiveTextSegmentAppended` for a committed [segment] (a notification: the text is
   * pulled with getLiveTextBufferSegments). The values are read here, on the calling thread;
   * [onMainThread] delivers the event from the main looper (posted unless already on it).
   */
  fun emitTextSegmentAppended(
    context: ReactApplicationContext,
    liveBufferId: String,
    segment: TextSegment,
    totalSegments: Int,
    onMainThread: Boolean,
  ) {
    val payload =
      TextBufferNative.nativeBuildSegmentAppendedPayload(
        liveBufferId,
        segment.source,
        segment.segmentIndex,
        segment.text.length,
        totalSegments,
      ) ?: return
    val emit = Runnable {
      guarded("pipelineLiveTextSegmentAppended") {
        emitter(context)
          .emit(
            "pipelineLiveTextSegmentAppended",
            JniWritables.soValueMap(payload, TextErrorCodes.INTERNAL_ERROR),
          )
      }
    }
    if (!onMainThread || Looper.myLooper() == Looper.getMainLooper()) {
      emit.run()
    } else {
      mainHandler.post(emit)
    }
  }
}
