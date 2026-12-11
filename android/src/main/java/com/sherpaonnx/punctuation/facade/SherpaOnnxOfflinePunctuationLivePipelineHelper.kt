package com.sherpaonnx.punctuation.facade

import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.pipeline.PunctuationOfflineLivePipelineWorker
import com.sherpaonnx.text.pipeline.TextPipelineRegistry

internal class SherpaOnnxOfflinePunctuationLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val punctuationHelper: SherpaOnnxPunctuationHelper,
  private val logTag: String,
) {

  fun startPunctuationOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      val attachedSegmentationEngineId =
        options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject(
          "PUNCTUATION_INVALID_ARGUMENT",
          "attachedSegmentationEngineId is required"
        )
        return
      }

      val segmentLiveBufferId = options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isEmpty()) {
        promise.reject(
          "PUNCTUATION_INVALID_ARGUMENT",
          "segmentLiveBufferId is required"
        )
        return
      }

      if (!punctuationHelper.hasOfflineEngine(instanceId)) {
        promise.reject(
          "PUNCTUATION_INSTANCE_NOT_FOUND",
          "Offline punctuation instance not found: $instanceId"
        )
        return
      }

      promise.withLiveStart(
        PUNCTUATION_OFFLINE_LIVE_START,
        arrayOf(textInLiveBufferId, segmentLiveBufferId, textOutLiveBufferId),
      ) { _ ->
        val textInputNormalization =
          if (options.hasKey("textInputNormalization")) {
            options.getString("textInputNormalization")
          } else {
            null
          }
        val worker = PunctuationOfflineLivePipelineWorker(
          pipelineId = java.util.UUID.randomUUID().toString(),
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          textInput = OfflineLivePipelineWorker.TextInput(
            liveTextEntry = TextPipelineRegistry.liveHandle(textInLiveBufferId),
          ),
          instanceId = instanceId,
          textOutputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          textInputNormalization =
            PunctuationTextInputNormalization.resolve(
              textInputNormalization,
              PunctuationTextInputNormalization.DEFAULT_MODE_OFFLINE,
            ),
        )

        val pipelineId = StreamingPipelineRegistry.registerAndStart(worker) { completion ->
          emitPipelineCompletedEvent(completion)
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      }
    } catch (e: Exception) {
      Log.e(logTag, "startPunctuationOfflineLivePipeline failed: ${e.message}", e)
      promise.reject(
        "PUNCTUATION_FAILED",
        "live offline punctuation failed: ${e.message}",
        e
      )
    }
  }

  private fun emitPipelineCompletedEvent(completion: StreamingPipelineCompletion) {
    try {
      val payload = Arguments.createMap().apply {
        putString("pipelineId", completion.pipelineId)
        putString("reason", completion.reason)
        putDouble("chunksProcessed", completion.chunksProcessed.toDouble())
        putDouble("unitsRead", completion.unitsRead.toDouble())
        putDouble("unitsWritten", completion.unitsWritten.toDouble())
        if (completion.error != null) {
          putString("error", completion.error)
        } else {
          putNull("error")
        }
        if (completion.errorCode != null) {
          putString("errorCode", completion.errorCode)
        } else {
          putNull("errorCode")
        }
      }

      context
        .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
        .emit("streamingPipelineCompleted", payload)
    } catch (_: Exception) {
      // JS bridge might already be shutting down.
    }
  }

  companion object {
    /**
     * Live text in (recording), the live segment buffer the attached segmentation engine commits
     * to, live text out (recording). No cursor: the worker reads committed segments.
     */
    private val PUNCTUATION_OFFLINE_LIVE_START =
      LiveStartSpec(
        StartCodesId.PunctuationOfflineLive,
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.IN, LiveBufNeed.RECORDING),
        LiveBufferSpec(
          LiveBufKind.LIVE_SEG,
          LiveBufRole.IN,
          codesId = StartCodesId.PunctuationOfflineLiveSegment,
        ),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )
  }
}
