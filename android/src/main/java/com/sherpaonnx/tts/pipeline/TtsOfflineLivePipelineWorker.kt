package com.sherpaonnx.tts.pipeline

import com.sherpaonnx.errors.ProviderErrors
import com.sherpaonnx.audio.pipeline.LiveAppendOrigin
import com.sherpaonnx.audio.pipeline.LiveAudioPipelineWriter
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.livePipeline.PipelineFailureException
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.tts.core.TtsEngineInstance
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
  private val ttsInstance: TtsEngineInstance,
  private val audioOutputEntry: LiveEntry,
  private val defaultSid: Int = 0,
  private val defaultSpeed: Float = 1.0f,
  private val defaultLang: String? = null,
  private val defaultNumSteps: Int? = null,
  private val defaultPhonemeCodepoints: Array<IntArray>? = null,
  private val defaultTokens: Array<Array<String>>? = null,
  private val voiceClone: TtsVoiceCloneConfig? = null,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = null,
  textInput = textInput,
) {

  override val outOfMemoryCode = "TTS_OUT_OF_MEMORY"
  override val failureCode = "TTS_GENERATE_FAILED"
  override val featureName = "text-to-speech"

  /**
   * Audio of a generate result. A failed result is reported with the native error code
   * (`TTS_OUT_OF_MEMORY`, `TTS_NOT_INITIALIZED`, `TTS_GENERATE_FAILED`, ...) instead of dropping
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
    if (code == "TTS_EMPTY_OUTPUT") return null
    // A generate that failed off cpu: TTS_PROVIDER_FAILED, with the provider in the text.
    ProviderErrors.throwIfProviderFailure(raw)
    throw PipelineFailureException(
      code = code,
      message = message,
      // Without a lexicon every plain-text segment fails the same way.
      fatal = code == outOfMemoryCode || code == "TTS_LEXICON_MISSING",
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

  private val outputs = LiveOutputs(StartCodesId.Tts, listOf(LiveOutput(LiveBufKind.LIVE_AUDIO, audioOutputEntry.bufferId)))
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val text = segment as? CommittedSegmentRef.Text ?: return
    // A stopped pipeline does not start the committed spans that are still queued.
    if (isStopRequested) return
    val hasPhonemes =
      defaultPhonemeCodepoints != null ||
        defaultTokens != null ||
        voiceClone?.phonemeCodepoints != null ||
        voiceClone?.tokens != null
    if (text.text.isBlank() && !hasPhonemes) return

    val effectiveSid = (text.meta?.get("sid") as? Number)?.toInt() ?: defaultSid
    val effectiveSpeed = (text.meta?.get("speed") as? Number)?.toFloat() ?: defaultSpeed

    if (!ttsInstance.hasEngine()) return
    val gateKey = ttsInstance.gateKey()
    if (!NativeInstanceGate.beginUse(gateKey)) return

    val audioPair = try {
      when {
        voiceClone != null -> {
          readGenerated(
            TtsNative.nativeGenerateWithOptionsWithProgress(
              instanceId = ttsInstance.instanceId,
              text = text.text,
              sid = effectiveSid,
              speed = effectiveSpeed,
              applyNumSteps = true,
              numSteps = voiceClone.numSteps,
              silenceScale = voiceClone.silenceScale,
              referenceAudio = null,
              referenceSampleRate = 0,
              referenceText = voiceClone.referenceText,
              referenceBufferId = voiceClone.referenceBufferId,
              extra = null,
              phonemeCodepoints = voiceClone.phonemeCodepoints ?: defaultPhonemeCodepoints,
              tokens = voiceClone.tokens ?: defaultTokens,
              textBufferId = null,
              progressCallback = continueUnlessStopped,
            )
          )
        }
        defaultNumSteps != null -> {
          val extra =
            if (!defaultLang.isNullOrBlank()) hashMapOf("lang" to defaultLang) else null
          readGenerated(
            TtsNative.nativeGenerateWithOptionsWithProgress(
              instanceId = ttsInstance.instanceId,
              text = text.text,
              sid = effectiveSid,
              speed = effectiveSpeed,
              applyNumSteps = true,
              numSteps = defaultNumSteps,
              silenceScale = 0.2f,
              referenceAudio = null,
              referenceSampleRate = 0,
              referenceText = null,
              extra = extra,
              phonemeCodepoints = defaultPhonemeCodepoints,
              tokens = defaultTokens,
              referenceBufferId = null,
              textBufferId = null,
              progressCallback = continueUnlessStopped,
            )
          )
        }
        !defaultLang.isNullOrBlank() ||
          defaultPhonemeCodepoints != null ||
          defaultTokens != null -> {
          val extra =
            if (!defaultLang.isNullOrBlank()) hashMapOf("lang" to defaultLang) else null
          readGenerated(
            TtsNative.nativeGenerateWithOptionsWithProgress(
              instanceId = ttsInstance.instanceId,
              text = text.text,
              sid = effectiveSid,
              speed = effectiveSpeed,
              applyNumSteps = false,
              numSteps = 5,
              silenceScale = 0.2f,
              referenceAudio = null,
              referenceSampleRate = 0,
              referenceText = null,
              extra = extra,
              phonemeCodepoints = defaultPhonemeCodepoints,
              tokens = defaultTokens,
              referenceBufferId = null,
              textBufferId = null,
              progressCallback = continueUnlessStopped,
            )
          )
        }
        else -> readGenerated(
          TtsNative.nativeGenerateWithProgress(
            ttsInstance.instanceId,
            text.text,
            effectiveSid,
            effectiveSpeed,
            null,
            continueUnlessStopped,
          )
        )
      }
    } finally {
      NativeInstanceGate.endUse(gateKey)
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
