package com.sherpaonnx.stt.facade

import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.stt.pipeline.SttOfflineLivePipelineWorker
import com.sherpaonnx.text.pipeline.TextPipelineRegistry

internal class SherpaOnnxOfflineSttLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val sttHelper: SherpaOnnxSttHelper,
  private val logTag: String,
) {
  /**
   * Busy policy: STT runs one live pipeline per instance; a second start while it runs is
   * refused with STT_PIPELINE_ALREADY_RUNNING (after its buffer check).
   */
  private val livePipelines = InstancePipelines()

  fun startSttOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      val attachedSegmentationEngineId = options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: attachedSegmentationEngineId is required",
        )
        return
      }

      val segmentLiveBufferId = options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: segmentLiveBufferId is required",
        )
        return
      }

      if (!sttHelper.hasNativeInstance(instanceId)) {
        promise.reject("STT_INSTANCE_NOT_FOUND", "Offline STT instance not found: $instanceId")
        return
      }

      promise.withLiveStart(
        STT_OFFLINE_LIVE_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, textOutLiveBufferId),
      ) { lease ->
        // Check and register under one lock: two starts at once cannot both pass.
        val pipelineId =
          synchronized(livePipelines) {
            if (livePipelines.isRunning(instanceId)) {
              null
            } else {
              val worker = SttOfflineLivePipelineWorker(
                pipelineId = java.util.UUID.randomUUID().toString(),
                attachedSegmentationEngineId = attachedSegmentationEngineId,
                audioInputRef = OfflineLivePipelineWorker.AudioInput(
                  liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
                  liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
                  audio = lease.liveAudioInput(0, audioInLiveBufferId),
                ),
                instanceId = instanceId,
                sttHelper = sttHelper,
                textOutputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
              )
              StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
                livePipelines.clear(instanceId, completion.pipelineId)
                emitPipelineCompletedEvent(completion)
              }.also { livePipelines.track(instanceId, it) }
            }
          }
        if (pipelineId == null) {
          promise.reject("STT_PIPELINE_ALREADY_RUNNING", "STT pipeline already running for instance: $instanceId")
          return@withLiveStart
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      }
    } catch (e: Exception) {
      Log.e(logTag, "startSttOfflineLivePipeline failed: ${e.message}", e)
      promise.reject("STT_TRANSCRIBE_FAILED", "live offline STT failed: ${e.message}", e)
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
     * Live audio in and live text out, both recording; the live segment buffer the attached
     * segmentation engine commits to. No cursor: the worker reads committed segments.
     */
    private val STT_OFFLINE_LIVE_START =
      LiveStartSpec(
        StartCodesId.Stt,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        LiveBufferSpec(
          LiveBufKind.LIVE_TEXT,
          LiveBufRole.OUT,
          LiveBufNeed.RECORDING,
        ),
      )
  }
}
