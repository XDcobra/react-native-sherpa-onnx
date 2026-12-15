package com.sherpaonnx.speakeridentification.pipeline

import android.util.Log
import com.sherpaonnx.speakerembedding.core.SpeakerEmbeddingErrorCodes
import com.sherpaonnx.speakeridentification.core.SpeakerIdentificationErrorCodes
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.speakerembedding.facade.SherpaOnnxSpeakerEmbeddingHelper
import org.json.JSONObject
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

internal class SpeakerIdentificationOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  private val audioInputRef: AudioInput,
  private val audioInBufferId: String,
  private val embeddingHelper: SherpaOnnxSpeakerEmbeddingHelper,
  private val instanceId: String,
  private val managerId: String,
  private val threshold: Float,
  private val segmentsOutEntry: LiveSegmentEntry,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = audioInputRef,
  textInput = null,
) {

  override val outOfMemoryCode = SpeakerIdentificationErrorCodes.OUT_OF_MEMORY
  override val failureCode = SpeakerIdentificationErrorCodes.LABEL_FAILED
  override val featureName = "speaker identification"

  /**
   * The extractor or the manager of the run was destroyed or re-initialized under it (one native
   * lease per call; the registry's quiesce step stops this pipeline): it ends quietly as stopped.
   */
  override fun isEngineGone(e: Throwable) =
    e is NativeCodedException && e.code == INSTANCE_NOT_FOUND_CODE

  /** The extractor's own out-of-memory code (a coded native error) ends the run as out of memory. */
  override fun isModuleOutOfMemory(e: Throwable) =
    e is NativeCodedException && e.code == SpeakerEmbeddingErrorCodes.OUT_OF_MEMORY

  private val outputs = LiveOutputs(StartCodesId.SpeakerIdentification, listOf(LiveOutput(LiveBufKind.LIVE_SEG, segmentsOutEntry.bufferId)))
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val speech = segment as? CommittedSegmentRef.Speech ?: return
    val frameCount = (speech.endSample - speech.startSample).coerceAtLeast(0)
    if (frameCount == 0) return

    val samples = audioInputRef.audio.samplesSlice(
      startFrame = speech.startSample,
      frameCount = frameCount,
    )
    if (samples.isEmpty()) return

    Log.d(
      TAG,
      "label span start=${speech.startSample} end=${speech.endSample} frames=${samples.size} sr=${speech.sampleRate}",
    )

    val embedding = embeddingHelper.computeEmbeddingFromSamples(
      instanceId = instanceId,
      samples = samples,
      sampleRate = speech.sampleRate,
    )
    val matched = embeddingHelper.searchSpeaker(
      managerId = managerId,
      embedding = embedding,
      threshold = threshold,
    ).trim()
    val speakerName = matched.ifEmpty { null }

    Log.d(
      TAG,
      "search result speaker=${speakerName ?: "null"} dim=${embedding.size} threshold=$threshold",
    )

    val payloadJson = JSONObject().apply {
      put("source", "sid")
      if (speakerName == null) {
        put("speakerName", JSONObject.NULL)
      } else {
        put("speakerName", speakerName)
      }
    }.toString()

    val sourceAudioBufferId =
      speech.sourceAudioBufferId.ifBlank { audioInBufferId }

    segmentsOutEntry.appendSegment(
      kind = "speech",
      sourceAudioBufferId = sourceAudioBufferId,
      startSample = speech.startSample,
      endSample = speech.endSample,
      sampleRate = speech.sampleRate,
      durationUs = speech.durationUs,
      confidence = speech.confidence,
      payloadJson = payloadJson,
      forceEmitAppendedEvent = true,
    )
    addUnitsWritten(1)
  }

  companion object {
    private const val TAG = "SherpaOnnx:sid-live"

    /** The code of the shared native instance rule (the extractor or the manager is gone). */
    private const val INSTANCE_NOT_FOUND_CODE = SpeakerEmbeddingErrorCodes.INSTANCE_NOT_FOUND
  }
}
