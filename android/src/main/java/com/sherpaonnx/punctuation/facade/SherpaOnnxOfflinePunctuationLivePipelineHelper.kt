package com.sherpaonnx.punctuation.facade

import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.pipeline.PunctuationOfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.text.pipeline.TextPipelineRegistry

internal class SherpaOnnxOfflinePunctuationLivePipelineHelper(
  private val context: ReactApplicationContext,
  private val punctuationHelper: SherpaOnnxPunctuationHelper,
  private val logTag: String,
) {
  /**
   * Busy policy: a new start stops the running pipeline of the instance (after its buffer check).
   * The registry's quiesce step of a re-init or destroy stops it through the same tracker.
   */
  private val livePipelines = punctuationHelper.livePipelines

  fun startPunctuationOfflineLivePipeline(
    instanceId: String,
    textInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startPunctuationOfflineLivePipeline(reservation, instanceId, textInLiveBufferId, textOutLiveBufferId, options, promise)
    }
  }

  private fun startPunctuationOfflineLivePipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    textInLiveBufferId: String,
    textOutLiveBufferId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure.
      punctuationHelper.requireInstance(instanceId)
      val attachedSegmentationEngineId =
        options.getString("attachedSegmentationEngineId")?.trim().orEmpty()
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

      promise.withLiveStart(
        PUNCTUATION_OFFLINE_LIVE_START,
        arrayOf(textInLiveBufferId, segmentLiveBufferId, textOutLiveBufferId),
      ) { _ ->
        if (!livePipelines.replaceActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "PUNCTUATION_PIPELINE_ALREADY_RUNNING",
            "Punctuation pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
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
            liveSegmentEntry = SegmentPipelineRegistry.liveHandle(segmentLiveBufferId),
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
          livePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            PunctuationErrorCodes.NOT_FOUND,
            "Punctuation instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }

        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      }
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e(logTag, "startPunctuationOfflineLivePipeline failed: ${e.message}", e)
      promise.reject(
        "PUNCTUATION_FAILED",
        "live offline punctuation failed: ${e.message}",
        e
      )
    }
  }

  companion object {
    /**
     * Live text in (recording), the live segment buffer the attached segmentation engine commits
     * to, live text out (recording). No cursor: the worker reads committed segments.
     */
    private val PUNCTUATION_OFFLINE_LIVE_START =
      LiveStartSpec(
        StartCodesId.Punctuation,
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.IN, LiveBufNeed.RECORDING),
        LiveBufferSpec(
          LiveBufKind.LIVE_SEG,
          LiveBufRole.IN,
        ),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )
  }
}
