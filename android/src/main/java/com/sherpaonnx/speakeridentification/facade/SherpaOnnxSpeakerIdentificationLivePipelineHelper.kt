package com.sherpaonnx.speakeridentification.facade

import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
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
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.speakerembedding.facade.SherpaOnnxSpeakerEmbeddingHelper
import com.sherpaonnx.speakeridentification.pipeline.SpeakerIdentificationOfflineLivePipelineWorker

internal class SherpaOnnxSpeakerIdentificationLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val embeddingHelper: SherpaOnnxSpeakerEmbeddingHelper,
  private val logTag: String,
) {
  /** Busy policy: a new start stops the running pipeline of the instance (after its buffer check). */
  private val livePipelines = InstancePipelines()

  fun startSpeakerIdentificationOfflineLivePipeline(
    instanceId: String,
    managerId: String,
    audioInLiveBufferId: String,
    segmentsOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      if (instanceId.isBlank()) {
        promise.reject(ERR_INVALID, "instanceId is required")
        return
      }
      if (managerId.isBlank()) {
        promise.reject(ERR_INVALID, "managerId is required")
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

      if (!options.hasKey("threshold") || options.isNull("threshold")) {
        promise.reject(ERR_INVALID, "threshold is required")
        return
      }
      val threshold = options.getDouble("threshold").toFloat()
      if (!threshold.isFinite()) {
        promise.reject(ERR_INVALID, "threshold must be a finite number")
        return
      }

      promise.withLiveStart(
        SPEAKER_IDENTIFICATION_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, segmentsOutLiveBufferId),
      ) { lease ->
        if (!livePipelines.stopActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING",
            "Speaker identification pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val pipelineId = "sid_live_" + java.util.UUID.randomUUID().toString()
        val worker = SpeakerIdentificationOfflineLivePipelineWorker(
          pipelineId = pipelineId,
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          audioInputRef = OfflineLivePipelineWorker.AudioInput(
            liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
            audio = lease.liveAudioInput(0, audioInLiveBufferId),
          ),
          audioInBufferId = audioInLiveBufferId,
          embeddingHelper = embeddingHelper,
          instanceId = instanceId,
          managerId = managerId,
          threshold = threshold,
          segmentsOutEntry = SegmentPipelineRegistry.liveHandle(segmentsOutLiveBufferId),
        )

        val registeredId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          emitPipelineCompletedEvent(completion)
        }
        livePipelines.track(instanceId, registeredId)

        val out = Arguments.createMap()
        out.putString("pipelineId", registeredId)
        promise.resolve(out)
      }
    } catch (e: Exception) {
      Log.e(logTag, "startSpeakerIdentificationOfflineLivePipeline failed: ${e.message}", e)
      promise.reject(ERR_START_FAILED, "live SID failed: ${e.message}", e)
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
    private const val ERR_INVALID = "SPEAKER_IDENTIFICATION_INVALID_ARGUMENT"

    /**
     * Live audio in (recording), the live segment buffer the attached segmentation engine commits
     * to, and the live segments out (recording). No cursor: the worker reads committed segments.
     */
    private val SPEAKER_IDENTIFICATION_START =
      LiveStartSpec(
        StartCodesId.SpeakerIdentification,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )
    private const val ERR_START_FAILED = "SPEAKER_IDENTIFICATION_LABEL_FAILED"
  }
}
