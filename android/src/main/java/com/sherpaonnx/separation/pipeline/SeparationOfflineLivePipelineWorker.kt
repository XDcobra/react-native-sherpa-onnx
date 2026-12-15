package com.sherpaonnx.separation.pipeline

import android.util.Log
import com.sherpaonnx.audio.pipeline.LiveAppendOrigin
import com.sherpaonnx.audio.pipeline.LiveAudioPipelineWriter
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.separation.core.SeparationErrorCodes
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

internal class SeparationOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  private val audioInputRef: AudioInput,
  private val processSeparation: (FloatArray, Int) -> Array<FloatArray>?,
  private val audioOutputEntries: List<LiveEntry>,
  /** Rate the engine returns the stems at (the model's output rate; it resamples the chunk). */
  private val stemSampleRate: Int,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = audioInputRef,
  textInput = null,
) {
  override val outOfMemoryCode = SeparationErrorCodes.SEPARATION_OUT_OF_MEMORY
  override val failureCode = SeparationErrorCodes.SEPARATION_FAILED
  override val featureName = "source separation"

  override fun isEngineGone(e: Throwable) =
    e is NativeCodedException && e.code == SeparationErrorCodes.SEPARATION_INSTANCE_NOT_FOUND

  private val outputs = LiveOutputs(
    StartCodesId.Separation,
    audioOutputEntries.map { LiveOutput(LiveBufKind.LIVE_AUDIO, it.bufferId) },
  )
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val speech = segment as? CommittedSegmentRef.Speech
      ?: error("Expected speech segment in separation live overload")

    val frameCount = (speech.endSample - speech.startSample).coerceAtLeast(0)
    if (frameCount == 0) return

    val pcm = audioInputRef.audio.samplesSlice(
      startFrame = speech.startSample,
      frameCount = frameCount,
    )
    if (pcm.isEmpty()) return

    Log.i(
      SeparationErrorCodes.TAG,
      "liveSeparation segment: pipelineId=$pipelineId frames=$frameCount " +
        "sampleRate=${speech.sampleRate} start=${speech.startSample} end=${speech.endSample}",
    )
    val stems = processSeparation(pcm, speech.sampleRate)
      ?: error("SEPARATION_FAILED: native separation returned null")
    if (stems.size != audioOutputEntries.size) {
      error(
        "SEPARATION_FAILED: expected ${audioOutputEntries.size} stems, got ${stems.size}",
      )
    }

    var stem0SamplesWritten = 0L
    for (i in audioOutputEntries.indices) {
      val stemSamples = stems[i]
      if (stemSamples.isEmpty()) continue

      val output = audioOutputEntries[i]
      if (output.sampleRate != speech.sampleRate) {
        error(
          "SEPARATION_SAMPLE_RATE_MISMATCH: live audio out[$i] is ${output.sampleRate} Hz; chunk is ${speech.sampleRate} Hz",
        )
      }

      val result = output.tryAppendSamples(
        samples = stemSamples,
        inputSampleRate = if (stemSampleRate > 0) stemSampleRate else speech.sampleRate,
        origin = LiveAppendOrigin.Pipeline(LiveAudioPipelineWriter.SEPARATION),
      )
      if (result == LiveEntry.AppendResult.BUFFER_FINALIZED) {
        endOnRefusedOutput()
        return
      }
      if (result == LiveEntry.AppendResult.APPENDED && i == 0) {
        stem0SamplesWritten = stemSamples.size.toLong()
      }
    }

    if (stem0SamplesWritten > 0) {
      addUnitsWritten(stem0SamplesWritten)
    }
  }
}
