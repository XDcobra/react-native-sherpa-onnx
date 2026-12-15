package com.sherpaonnx.slid.facade

import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.slid.core.LanguageIdErrorCodes
import com.sherpaonnx.slid.pipeline.SlidOfflineLivePipelineWorker
import com.sherpaonnx.text.pipeline.TextPipelineRegistry

internal class SherpaOnnxLanguageIdLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val languageIdHelper: SherpaOnnxLanguageIdHelper,
  private val logTag: String,
) {
  /**
   * The pipelines of the instances live in the engine helper: its registry quiesce step (destroy,
   * re-init) stops them. Busy policy: a new start stops the running pipeline of the instance
   * (after its buffer check).
   */
  private val livePipelines get() = languageIdHelper.livePipelines

  fun startLanguageIdOfflineLivePipeline(
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startLanguageIdOfflineLivePipeline(
        reservation, instanceId, audioInLiveBufferId, textOutLiveBufferId, options, promise,
      )
    }
  }

  private fun startLanguageIdOfflineLivePipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure.
      languageIdHelper.checkInstance(instanceId)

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

      promise.withLiveStart(
        LANGUAGE_ID_START,
        arrayOf(audioInLiveBufferId, segmentLiveBufferId, textOutLiveBufferId, targetSegmentLiveBufferId),
      ) { lease ->
        if (!livePipelines.replaceActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "LANGUAGE_ID_PIPELINE_ALREADY_RUNNING",
            "Language ID pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val pipelineId = "slid_live_" + java.util.UUID.randomUUID().toString()
        val worker = SlidOfflineLivePipelineWorker(
          pipelineId = pipelineId,
          attachedSegmentationEngineId = attachedSegmentationEngineId,
          audioInputRef = OfflineLivePipelineWorker.AudioInput(
            liveAudioEntry = PipelineAudioRegistry.liveHandle(audioInLiveBufferId, lease.sampleRate(0)),
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
            audio = lease.liveAudioInput(0, audioInLiveBufferId),
          ),
          audioInBufferId = audioInLiveBufferId,
          languageIdHelper = languageIdHelper,
          instanceId = instanceId,
          textOutputEntry = TextPipelineRegistry.liveHandle(textOutLiveBufferId),
          segmentsOutEntry =
            targetSegmentLiveBufferId.takeIf { it.isNotEmpty() }?.let { SegmentPipelineRegistry.liveHandle(it) },
        )

        val registeredId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(registeredId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(registeredId)
          promise.reject(
            LanguageIdErrorCodes.INSTANCE_NOT_FOUND,
            "Language identification instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", registeredId)
        promise.resolve(out)
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e(logTag, "startLanguageIdOfflineLivePipeline failed: ${e.message}", e)
      promise.reject(
        LanguageIdErrorCodes.IDENTIFY_FAILED,
        "live SLID failed: ${e.message}",
        e,
      )
    }
  }

  companion object {
    /**
     * Live audio in (recording), the live segment buffer the attached segmentation engine commits
     * to, live text out and the optional target segments out (recording). No cursor: the worker
     * reads committed segments.
     */
    private val LANGUAGE_ID_START =
      LiveStartSpec(
        StartCodesId.LanguageId,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.IN),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.OUT, LiveBufNeed.RECORDING, optional = true),
      )
  }
}
