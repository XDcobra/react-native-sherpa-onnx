package com.sherpaonnx.tts.pipeline

import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.audio.pipeline.LiveAppendOrigin
import com.sherpaonnx.audio.pipeline.LiveAudioPipelineWriter
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.tts.core.TtsErrorCodes
import com.sherpaonnx.tts.nativeapi.TtsGenerateProgressCallback
import com.sherpaonnx.tts.nativeapi.TtsNative
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

/**
 * TTS offline live pipeline worker — batch generate per committed segment via shared CXX.
 */
internal class TtsOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  textInput: OfflineLivePipelineWorker.TextInput,
  private val instanceId: String,
  private val audioOutputEntry: LiveEntry,
  /** The scalar generation options of the start (sid, speed, silenceScale, numSteps, lang, the reference, ...). */
  private val options: HashMap<String, Any>,
  private val extra: HashMap<String, Any>?,
  private val phonemeCodepoints: Array<IntArray>?,
  private val tokens: Array<Array<String>>?,
  /**
   * The hold of the reference audio of the start ([TtsNative.nativeHoldReference]), kept for the whole
   * run like the iOS worker keeps its view: the voice clone reference stays valid even when its
   * buffer id is released meanwhile. 0 without a voice clone. Ended when the worker is released.
   */
  private val referenceHold: Long,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = null,
  textInput = textInput,
) {

  override val outOfMemoryCode = TtsErrorCodes.OUT_OF_MEMORY
  override val failureCode = TtsErrorCodes.GENERATE_FAILED
  override val featureName = "text-to-speech"

  /**
   * The engine was destroyed or re-initialized under this worker (a generate answers
   * TTS_INSTANCE_NOT_FOUND, as a result or as a thrown coded error): the worker ends quietly as
   * stopped, the same as the STT live workers (no error, completion reason `stopped`).
   */
  override fun isEngineGone(e: Throwable): Boolean =
    (e is NativeCodedException && e.code == TtsErrorCodes.INSTANCE_NOT_FOUND) ||
      (e is PipelineFailureException && e.code == TtsErrorCodes.INSTANCE_NOT_FOUND)

  /**
   * Audio of a generate result. A failed result is reported with the native error code
   * (`TTS_OUT_OF_MEMORY`, `TTS_INSTANCE_NOT_FOUND`, `TTS_GENERATE_FAILED`, ...) instead of dropping
   * the segment; a successful result or an empty-output result without audio stays silent.
   * Blank segments never reach this point: [onSegmentCommitted] skips them first.
   */
  private fun readGenerated(raw: HashMap<String, Any>?): Pair<FloatArray, Int>? {
    // A run that ended because of a stop reports no audio and no error.
    if (isStopRequested) return null
    val audio = TtsNative.readAudioResult(raw)
    if (audio != null) return audio
    if (raw != null && raw["success"] as? Boolean == true) return null
    val (code, message) = TtsNative.generateError(raw)
    if (code == TtsErrorCodes.EMPTY_OUTPUT) return null
    // A generate that failed off cpu: TTS_PROVIDER_FAILED, with the provider in the text.
    ProviderErrors.throwIfProviderFailure(raw)
    throw PipelineFailureException(
      code = code,
      message = message,
      // Without a lexicon every plain-text segment fails the same way.
      fatal = code == outOfMemoryCode || code == TtsErrorCodes.LEXICON_MISSING,
    )
  }

  /**
   * Generation callback: returning 0 ends the model after the current sentence (after the
   * current flow-matching step for ZipVoice). It ends only for stop/release; flush and reset
   * never cancel a segment.
   */
  private val continueUnlessStopped = TtsGenerateProgressCallback { _ ->
    if (isStopRequested) 0 else 1
  }

  override fun onRelease() {
    if (referenceHold != 0L) TtsNative.nativeReleaseReference(referenceHold)
  }

  private val outputs = LiveOutputs(StartCodesId.Tts, listOf(LiveOutput(LiveBufKind.LIVE_AUDIO, audioOutputEntry.bufferId)))
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val text = segment as? CommittedSegmentRef.Text ?: return
    // A stopped pipeline does not start the committed spans that are still queued.
    if (isStopRequested) return
    val hasPhonemes = phonemeCodepoints != null || tokens != null
    if (text.text.isBlank() && !hasPhonemes) return

    // The options of the start; the sid and speed of the segment win. The shared C++ resolves
    // them on every call (defaults, ranges, lang / extra, the model type policy).
    val segmentOptions = HashMap(options)
    (text.meta?.get("sid") as? Number)?.let { segmentOptions["sid"] = it.toDouble() }
    (text.meta?.get("speed") as? Number)?.let { segmentOptions["speed"] = it.toDouble() }

    // One native lease per call: a re-init stops this pipeline first (quiesce) and then waits for
    // the call to end; a destroy frees the engine when the call ends. A call that finds the engine
    // gone answers TTS_INSTANCE_NOT_FOUND and the worker ends quietly as stopped (isEngineGone).
    val audioPair = try {
      readGenerated(
        TtsNative.nativeGenerate(
          instanceId = instanceId,
          text = text.text,
          textBufferId = null,
          options = segmentOptions,
          extra = extra,
          phonemeCodepoints = phonemeCodepoints,
          tokens = tokens,
          live = true,
          progressCallback = continueUnlessStopped,
          referenceHold = referenceHold,
        )
      )
    } catch (e: NativeCodedException) {
      if (isStopRequested) return
      throw e
    }

    // A run that ended because of a stop returned null above; one that finished just as the
    // stop arrived is dropped too, like a cancelled batch synthesis.
    if (isStopRequested) return
    val (samples, sampleRate) = audioPair ?: return
    if (samples.isNotEmpty()) {
      val result = audioOutputEntry.tryAppendSamples(
        samples,
        sampleRate,
        LiveAppendOrigin.Pipeline(LiveAudioPipelineWriter.TTS),
      )
      if (result == com.sherpaonnx.audio.pipeline.LiveEntry.AppendResult.BUFFER_FINALIZED) {
        endOnRefusedOutput()
        return
      }
      if (result == com.sherpaonnx.audio.pipeline.LiveEntry.AppendResult.APPENDED) {
        addUnitsWritten(samples.size.toLong())
      }
    }
  }
}
