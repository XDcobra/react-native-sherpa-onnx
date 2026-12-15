package com.sherpaonnx.enhancement.pipeline

import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.enhancement.core.EnhancementErrorCodes
import com.sherpaonnx.enhancement.facade.SherpaOnnxEnhancementHelper
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

internal class EnhancementOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  private val audioInputRef: AudioInput,
  private val instanceId: String,
  private val audioOutputEntry: LiveEntry,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = audioInputRef,
  textInput = null,
) {
  override val outOfMemoryCode = EnhancementErrorCodes.ENHANCEMENT_OUT_OF_MEMORY
  override val failureCode = EnhancementErrorCodes.ENHANCEMENT_FAILED
  override val featureName = "speech enhancement"

  override fun isEngineGone(e: Throwable) =
    e is NativeCodedException && e.code == EnhancementErrorCodes.ENHANCEMENT_INSTANCE_NOT_FOUND

  private val outputs = LiveOutputs(StartCodesId.Enhancement, listOf(LiveOutput(LiveBufKind.LIVE_AUDIO, audioOutputEntry.bufferId)))
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val speech = segment as? CommittedSegmentRef.Speech
      ?: error("Expected speech segment in enhancement live overload")

    require(audioOutputEntry.sampleRate == speech.sampleRate) {
      "ENHANCEMENT_SAMPLE_RATE_MISMATCH: live audio out is ${audioOutputEntry.sampleRate} Hz; chunk is ${speech.sampleRate} Hz"
    }

    val frameCount = (speech.endSample - speech.startSample).coerceAtLeast(0)
    if (frameCount == 0) return

    val pcm = audioInputRef.audio.samplesSlice(
      startFrame = speech.startSample,
      frameCount = frameCount,
    )
    if (pcm.isEmpty()) return

    // One native lease per call: a re-init or destroy of the instance stops this pipeline first
    // (the registry's quiesce step) and waits for the call that runs.
    val denoised = SherpaOnnxEnhancementHelper.runOffline(instanceId, pcm, speech.sampleRate)
    if (denoised.samples.isNotEmpty()) {
      val result = audioOutputEntry.tryAppendSamples(
        samples = denoised.samples,
        // The denoiser returns audio at its model rate; the live buffer resamples to its own rate.
        inputSampleRate = if (denoised.sampleRate > 0) denoised.sampleRate else speech.sampleRate,
        origin = com.sherpaonnx.audio.pipeline.LiveAppendOrigin.Pipeline(
          com.sherpaonnx.audio.pipeline.LiveAudioPipelineWriter.ENHANCEMENT,
        ),
      )
      if (result == com.sherpaonnx.audio.pipeline.LiveEntry.AppendResult.BUFFER_FINALIZED) {
        endOnRefusedOutput()
        return
      }
      if (result == com.sherpaonnx.audio.pipeline.LiveEntry.AppendResult.APPENDED) {
        addUnitsWritten(denoised.samples.size.toLong())
      }
    }
  }
}
