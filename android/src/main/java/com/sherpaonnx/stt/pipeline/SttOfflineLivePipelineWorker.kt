package com.sherpaonnx.stt.pipeline

import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.stt.core.SttErrorCodes
import com.sherpaonnx.stt.core.SttOutOfMemoryException
import com.sherpaonnx.stt.facade.SherpaOnnxSttHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry

internal class SttOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  private val audioInputRef: AudioInput,
  private val instanceId: String,
  private val sttHelper: SherpaOnnxSttHelper,
  private val textOutputEntry: LiveTextEntry,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = audioInputRef,
  textInput = null,
) {

  private val gateKey = "stt:$instanceId"

  /** Out of memory ends the pipeline: later segments would fail the same way. */
  private fun outOfMemoryFailure(detail: String?, cause: Throwable) = PipelineFailureException(
    code = SttErrorCodes.STT_OUT_OF_MEMORY,
    message = detail?.takeIf { it.isNotBlank() } ?: "Not enough memory for speech-to-text",
    fatal = true,
    cause = cause,
  )

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val speech = segment as? CommittedSegmentRef.Speech ?: return
    val frameCount = (speech.endSample - speech.startSample).coerceAtLeast(0)
    if (frameCount == 0) return

    if (!NativeInstanceGate.beginUse(gateKey)) return

    try {
      val samples = audioInputRef.liveAudioEntry.getSamplesSlice(
        startFrame = speech.startSample,
        frameCount = frameCount,
      )
      if (samples.isEmpty()) return
      val result = sttHelper.transcribeSamplesInternal(instanceId, samples, speech.sampleRate)

      textOutputEntry.commitSegment(
        text = result.text,
        tokens = result.tokens,
        timestampsUs = result.timestampsUs,
        source = "segmentation_engine",
      )
      addUnitsWritten(result.text.length.toLong())
    } catch (e: SttOutOfMemoryException) {
      throw outOfMemoryFailure(e.message, e)
    } catch (e: NativeOutOfMemoryException) {
      throw outOfMemoryFailure(e.message, e)
    } catch (e: OutOfMemoryError) {
      throw outOfMemoryFailure(e.message, e)
    } catch (e: PipelineFailureException) {
      throw e
    } catch (e: Exception) {
      // Not dropped silently: the pipeline error carries the code and the segment is reported.
      throw PipelineFailureException(
        code = SttErrorCodes.TRANSCRIBE_FAILED,
        message = e.message?.takeIf { it.isNotBlank() } ?: "Failed to transcribe a speech segment",
        cause = e,
      )
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
  }
}
