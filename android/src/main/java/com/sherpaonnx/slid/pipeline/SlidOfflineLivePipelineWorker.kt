package com.sherpaonnx.slid.pipeline

import com.sherpaonnx.segment.pipeline.SegmentRecord
import android.os.SystemClock
import android.util.Log
import com.sherpaonnx.livePipeline.CommittedSegmentRef
import com.sherpaonnx.livePipeline.OfflineLivePipelineWorker
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.segment.pipeline.LiveSegmentEntry
import com.sherpaonnx.slid.core.LanguageIdDebug
import com.sherpaonnx.slid.core.LanguageIdErrorCodes
import com.sherpaonnx.slid.core.LanguageIdInstance
import com.sherpaonnx.slid.facade.SherpaOnnxLanguageIdHelper
import com.sherpaonnx.text.pipeline.LiveTextEntry
import org.json.JSONObject
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveOutput
import com.sherpaonnx.livePipeline.LiveOutputs

/**
 * Live-overload worker: on each speech commit, run Whisper SLID via shared C API
 * and commit the ISO language code to [textOutputEntry].
 */
internal class SlidOfflineLivePipelineWorker(
  pipelineId: String,
  attachedSegmentationEngineId: String,
  private val audioInputRef: AudioInput,
  private val audioInBufferId: String,
  private val languageIdHelper: SherpaOnnxLanguageIdHelper,
  private val slidInstance: LanguageIdInstance,
  private val textOutputEntry: LiveTextEntry,
  private val segmentsOutEntry: LiveSegmentEntry?,
) : OfflineLivePipelineWorker(
  pipelineId = pipelineId,
  attachedSegmentationEngineId = attachedSegmentationEngineId,
  audioInput = audioInputRef,
  textInput = null,
) {

  private val gateKey = slidInstance.gateKey()
  private val slidIdentity = slidInstance.instanceId.hashCode()

  init {
    LanguageIdDebug.lifecycle(
      "worker.created",
      "pipelineId=$pipelineId audioIn=$audioInBufferId instanceId=${slidInstance.instanceId} " +
        "segOut=${segmentsOutEntry?.bufferId ?: "-"}",
    )
  }

  override val outOfMemoryCode = LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY
  override val failureCode = LanguageIdErrorCodes.IDENTIFY_FAILED
  override val featureName = "language identification"

  private val outputs = LiveOutputs(
    StartCodesId.LanguageId,
    listOf(
      LiveOutput(LiveBufKind.LIVE_TEXT, textOutputEntry.bufferId),
      LiveOutput(LiveBufKind.LIVE_SEG, segmentsOutEntry?.bufferId.orEmpty()),
    ),
  )
  override fun liveOutputs(): LiveOutputs = outputs

  override fun onSegmentCommitted(segment: CommittedSegmentRef) {
    val speech = segment as? CommittedSegmentRef.Speech ?: return
    val frameCount = (speech.endSample - speech.startSample).coerceAtLeast(0)
    if (frameCount == 0) return

    val durationUs = if (speech.durationUs > 0L) {
      speech.durationUs
    } else {
      SegmentRecord.framesToUs(frameCount.toLong(), speech.sampleRate)
    }

    if (durationUs < MIN_DURATION_MS * 1000L) {
      Log.d(
        TAG,
        "skip short span start=${speech.startSample} end=${speech.endSample} " +
          "durationUs=$durationUs (min=${MIN_DURATION_MS} ms)",
      )
      return
    }

    val entry = audioInputRef.liveAudioEntry
    val snap = entry.debugIndexSnapshot()
    val startAbs = speech.startSample.toLong()
    val endAbs = speech.endSample.toLong()
    val startBeyondWritten = startAbs >= snap.written
    val startOutsideRingWindow =
      startAbs < snap.oldestInRing || startAbs >= snap.written

    LanguageIdDebug.sample(
      "pipelineId=$pipelineId start=$startAbs end=$endAbs frameCount=$frameCount " +
        "durationUs=$durationUs sampleRate=${speech.sampleRate} " +
        "startBeyondWritten=$startBeyondWritten startOutsideRingWindow=$startOutsideRingWindow " +
        "$snap",
    )

    val samples = audioInputRef.audio.samplesSlice(
      startFrame = speech.startSample,
      frameCount = frameCount,
    )

    val absMappedLen =
      if (startAbs >= snap.oldestInRing && startAbs < snap.written) {
        val rel = (startAbs - snap.oldestInRing).toInt()
        audioInputRef.audio.samplesSlice(rel, frameCount).size
      } else {
        -1
      }

    LanguageIdDebug.sample(
      "pipelineId=$pipelineId ringRelativeLen=${samples.size} absMappedLen=$absMappedLen " +
        "requested=$frameCount emptyRingSlice=${samples.isEmpty()} " +
        "indexMismatch=${absMappedLen >= 0 && absMappedLen != samples.size}",
    )

    if (samples.isEmpty()) {
      LanguageIdDebug.warn(
        "empty ring slice pipelineId=$pipelineId start=$startAbs end=$endAbs " +
          "frameCount=$frameCount $snap",
      )
      return
    }

    if (!NativeInstanceGate.beginUse(gateKey)) {
      LanguageIdDebug.warn(
        "live.skipReleased pipelineId=$pipelineId instanceId=${slidInstance.instanceId} " +
          "start=${speech.startSample} end=${speech.endSample}",
      )
      return
    }

    val opId = LanguageIdDebug.nextOpId()
    LanguageIdDebug.computeEnter(
      slidIdentity = slidIdentity,
      where = "live.onSegmentCommitted",
      opId = opId,
      detail = "pipelineId=$pipelineId samples=${samples.size} sr=${speech.sampleRate}",
    )
    val t0 = SystemClock.uptimeMillis()
    val lang: String
    try {
      LanguageIdDebug.lifecycle(
        "live.beforeCompute",
        "op=$opId pipelineId=$pipelineId samples=${samples.size}",
      )
      lang = languageIdHelper.computeForLive(
        slidInstance.instanceId,
        samples,
        speech.sampleRate,
      )
    } catch (t: Throwable) {
      LanguageIdDebug.warn(
        "live.computeThrowable op=$opId pipelineId=$pipelineId type=${t.javaClass.name} msg=${t.message}",
      )
      throw t
    } finally {
      LanguageIdDebug.computeLeave(
        slidIdentity = slidIdentity,
        where = "live.onSegmentCommitted",
        opId = opId,
        detail = "pipelineId=$pipelineId elapsedMs=${SystemClock.uptimeMillis() - t0}",
      )
      NativeInstanceGate.endUse(gateKey)
    }

    if (lang.isEmpty()) {
      Log.d(TAG, "empty lang for span start=${speech.startSample} end=${speech.endSample}")
      return
    }

    val startUs = SegmentRecord.framesToUs(speech.startSample.toLong(), speech.sampleRate)
    val endUs = SegmentRecord.framesToUs(speech.endSample.toLong(), speech.sampleRate)

    textOutputEntry.commitSegment(
      text = lang,
      tokens = emptyArray(),
      // The span as two token times: [startUs, endUs].
      timestampsUs = longArrayOf(startUs, endUs),
      source = "language_id",
      meta = mapOf("durationUs" to durationUs),
    )
    addUnitsWritten(lang.length.toLong())

    val out = segmentsOutEntry ?: return
    val sourceAudioBufferId = speech.sourceAudioBufferId.ifBlank { audioInBufferId }
    val payloadJson = JSONObject()
      .put("source", "languageId")
      .put("lang", lang)
      .toString()

    out.appendSegment(
      kind = "speech",
      sourceAudioBufferId = sourceAudioBufferId,
      startSample = speech.startSample,
      endSample = speech.endSample,
      sampleRate = speech.sampleRate,
      durationUs = durationUs,
      confidence = speech.confidence,
      payloadJson = payloadJson,
      forceEmitAppendedEvent = true,
    )
  }

  companion object {
    private const val TAG = "SherpaOnnx:slid-live"
    private const val MIN_DURATION_MS = 1500
  }
}
