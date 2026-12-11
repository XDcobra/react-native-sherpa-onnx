package com.sherpaonnx.audiotagging.facade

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
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.audiotagging.core.AudioTaggingErrorCodes
import com.sherpaonnx.audiotagging.pipeline.AudioTaggingOfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.text.pipeline.TextPipelineRegistry

internal class SherpaOnnxAudioTaggingLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val audioTaggingHelper: SherpaOnnxAudioTaggingHelper,
  private val logTag: String,
) {

  fun startAudioTaggingOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      if (instanceId.isBlank()) {
        promise.reject(AudioTaggingErrorCodes.INVALID_ARGUMENT, "instanceId is required")
        return
      }

      val attachedSegmentationEngineId =
        options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
      if (attachedSegmentationEngineId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: attachedSegmentationEngineId is required",
        )
        return
      }

      val segmentLiveBufferId =
        options.getString("segmentLiveBufferId")?.trim().orEmpty()
      if (segmentLiveBufferId.isEmpty()) {
        promise.reject(
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
          "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED: segmentLiveBufferId is required",
        )
        return
      }

      val targetSegmentLiveBufferId =
        if (options.hasKey("targetSegmentLiveBufferId") && !options.isNull("targetSegmentLiveBufferId")) {
          options.getString("targetSegmentLiveBufferId")?.trim().orEmpty()
        } else {
          ""
        }

      val instance = audioTaggingHelper.getInstance(instanceId)
      if (instance == null || !audioTaggingHelper.hasInstance(instanceId)) {
        promise.reject(
          AudioTaggingErrorCodes.NOT_INITIALIZED,
          "Audio tagging instance not found: $instanceId",
        )
        return
      }

      promise.withLiveStart(
        AUDIO_TAGGING_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, textOutLiveBufferId, targetSegmentLiveBufferId),
      ) { lease ->
        val topKOverride =
          if (options.hasKey("topK") && !options.isNull("topK")) {
            options.getDouble("topK").toInt()
          } else {
            null
          }
        val effectiveTopK = (topKOverride ?: instance.defaultTopK).coerceAtLeast(1)

        if (!audioTaggingHelper.stopActiveLivePipeline(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "AUDIO_TAGGING_PIPELINE_ALREADY_RUNNING",
            "Audio tagging pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }

        val pipelineId = "at_live_" + java.util.UUID.randomUUID().toString()
        val worker = AudioTaggingOfflineLivePipelineWorker(
          pipelineId = pipelineId,
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          audioInputRef = OfflineLivePipelineWorker.AudioInput(
            liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
            audio = lease.liveAudioInput(0, audioInLiveBufferId),
          ),
          audioInBufferId = audioInLiveBufferId,
          audioTaggingHelper = audioTaggingHelper,
          taggingInstance = instance,
          topK = effectiveTopK,
          textOutputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          segmentsOutEntry =
            targetSegmentLiveBufferId.takeIf { it.isNotEmpty() }?.let { SegmentPipelineRegistry.liveHandle(it) },
        )

        val registeredId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          audioTaggingHelper.clearLivePipeline(instanceId, completion.pipelineId)
          emitPipelineCompletedEvent(completion)
        }
        audioTaggingHelper.trackLivePipeline(instanceId, registeredId)

        val out = Arguments.createMap()
        out.putString("pipelineId", registeredId)
        promise.resolve(out)
      }
    } catch (e: Exception) {
      Log.e(logTag, "startAudioTaggingOfflineLivePipeline failed: ${e.message}", e)
      promise.reject(
        AudioTaggingErrorCodes.TAG_FAILED,
        "live audio tagging failed: ${e.message}",
        e,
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
     * Live audio in (recording), the live segment buffer the attached segmentation engine commits
     * to, live text out and the optional target segments out (recording). No cursor: the worker
     * reads committed segments.
     */
    private val AUDIO_TAGGING_START =
      LiveStartSpec(
        StartCodesId.AudioTagging,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.OUT, LiveBufNeed.RECORDING, optional = true),
      )
  }
}
