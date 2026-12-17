package com.sherpaonnx.events

import android.util.Log
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.bridge.JniWritables
import com.sherpaonnx.segment.pipeline.SegmentErrorCodes
import com.sherpaonnx.text.pipeline.TextErrorCodes

/**
 * The one Android emit step of the live text / segment events. The JS payload of each event is
 * built once in the shared C++ (common/events), arrives here as a plain map and is emitted
 * as it is: no field list lives in Kotlin.
 */
internal object LiveEvents {
  private const val TAG = "SherpaOnnx:events"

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

  /** `pipelineLiveTextSegmentAppended` for a native-built payload. */
  fun emitTextSegmentAppended(context: ReactApplicationContext, payload: Map<*, *>) {
    guarded("pipelineLiveTextSegmentAppended") {
      emitter(context).emit(
        "pipelineLiveTextSegmentAppended",
        JniWritables.soValueMap(payload, TextErrorCodes.INTERNAL_ERROR),
      )
    }
  }
}
