package com.sherpaonnx.punctuation.pipeline

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.facade.SherpaOnnxPunctuationHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

internal class PunctuationOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  textInput: OfflineLivePipelineWorker.TextInput,
  private val instanceId: String,
  private val textOutputEntry: LiveTextEntry,
  private val textInputNormalization: String = PunctuationTextInputNormalization.DEFAULT_MODE_OFFLINE,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = null,
  textInput = textInput,
) {

  override val outOfMemoryCode = PunctuationErrorCodes.OUT_OF_MEMORY
  override val failureCode = PunctuationErrorCodes.PUNCTUATE_FAILED
  override val featureName = "punctuation"

  override fun isEngineGone(e: Throwable) =
    e is NativeCodedException && e.code == PunctuationErrorCodes.NOT_FOUND

  private val outputs = LiveOutputs(StartCodesId.Punctuation, listOf(LiveOutput(LiveBufKind.LIVE_TEXT, textOutputEntry.bufferId)))
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val text = segment as? CommittedSegmentRef.Text ?: return
    if (text.text.isBlank()) return

    // One native lease per call: a re-init or destroy of the instance stops this pipeline first
    // (the registry's quiesce step) and waits for the call that runs.
    val normalized =
      PunctuationTextInputNormalization.normalize(
        text.text,
        textInputNormalization,
        PunctuationTextInputNormalization.DEFAULT_MODE_OFFLINE,
      )
    val punctuated = SherpaOnnxPunctuationHelper.addPunctuationOfflineOrThrow(instanceId, normalized)
    textOutputEntry.commitSegment(
      text = punctuated,
      source = "segmentation_engine",
      meta = mapOf("__segmentReason" to "punctuation")
    )
    addUnitsWritten(punctuated.length.toLong())
  }
}
