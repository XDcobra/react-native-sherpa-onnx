package com.sherpaonnx.alignment.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.alignment.core.AlignmentErrorCodes
import com.sherpaonnx.alignment.core.AlignmentOptionParsers
import com.sherpaonnx.alignment.core.AlignmentResultMapper
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.segment.pipeline.SegmentErrorCodes
import com.sherpaonnx.segment.pipeline.SegmentPipelineException
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import org.json.JSONObject
import java.util.HashMap
import kotlin.math.roundToInt

internal class SherpaOnnxAlignmentHelper {
  /**
   * Module shutdown: every idle engine is released (the native registry drains the runs that
   * still hold one). The engines, their sessions and the lease rules live in C++
   * (alignment/alignment-engine.h, common/init/SoEngineRegistry.h); this class keeps no instance
   * map and no executor: the module queues the runs (`runOffModuleRun`).
   */
  fun shutdown() {
    nativeShutdownAll()
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (alignment/sherpa-onnx-alignment-init.h: envelope, rows, kind, detect or validate), re-inits
   * the id in the engine registry (an init of an id that exists is a re-init) and names the code
   * of a failure (the alignment code row). An alignment engine has no live pipeline: the quiesce
   * step does nothing.
   */
  fun initializeAlignment(instanceId: String, options: ReadableMap, promise: Promise) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitialize(instanceId, optionMap, modelPaths, Runnable {}) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(AlignmentErrorCodes.ERR_INIT_FAILED, "Alignment initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message = (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Alignment engine init failed"
        Log.e(AlignmentErrorCodes.TAG, "initializeAlignment failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: AlignmentErrorCodes.ERR_INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      val hasModel = result["hasModel"] as? Boolean ?: false
      val out = Arguments.createMap()
      out.putString("instanceId", instanceId)
      out.putBoolean("hasModel", hasModel)
      if (hasModel) {
        (result["vocabPath"] as? String)?.takeIf { it.isNotEmpty() }?.let { out.putString("vocabPath", it) }
        ProviderErrors.putExecutionProvider(out, result)
      }
      promise.resolve(out)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e(AlignmentErrorCodes.TAG, "initializeAlignment failed", e)
      promise.reject(AlignmentErrorCodes.ERR_INIT_FAILED, "Alignment engine init failed: ${e.message}", e)
    }
  }

  /**
   * Destroy, deferred-free: native drops the id at once (no new use) and releases the engine when
   * its last running use ends. Never waits, never busy; an unknown id resolves.
   */
  fun destroyAlignment(instanceId: String, promise: Promise) {
    try {
      nativeUnload(instanceId, Runnable {})
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.w(AlignmentErrorCodes.TAG, "destroyAlignment native error: ${e.message}")
      promise.reject(AlignmentErrorCodes.ERR_DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  private data class VadaAnchor(
    val startSample: Int,
    val endSample: Int,
  )

  private fun splitTextUnits(text: String, granularity: String): List<String> {
    if (granularity == "word") {
      return text.trim().split(Regex("\\s+")).filter { it.isNotBlank() }
    }
    return text
      .split(Regex("(?<=[.!?])\\s+"))
      .map { it.trim() }
      .filter { it.isNotBlank() }
  }

  private fun unitWeight(unit: String): Double {
    val compact = unit.filterNot { it.isWhitespace() }
    return compact.length.coerceAtLeast(1).toDouble()
  }

  private fun mapUnitsToAnchorsMonotonicWeight(
    units: List<String>,
    anchors: List<VadaAnchor>,
  ): List<List<String>> {
    val out = MutableList(anchors.size) { mutableListOf<String>() }
    if (units.isEmpty() || anchors.isEmpty()) return out
    val anchorDurations = anchors.map { (it.endSample - it.startSample).coerceAtLeast(1).toDouble() }
    val totalAnchor = anchorDurations.sum().coerceAtLeast(1.0)
    val anchorCum = DoubleArray(anchorDurations.size)
    var accA = 0.0
    for (i in anchorDurations.indices) {
      accA += anchorDurations[i]
      anchorCum[i] = accA / totalAnchor
    }
    val unitWeights = units.map(::unitWeight)
    val totalUnits = unitWeights.sum().coerceAtLeast(1.0)
    var accU = 0.0
    for (i in units.indices) {
      val w = unitWeights[i]
      val mid = (accU + (w / 2.0)) / totalUnits
      var anchorIdx = 0
      while (anchorIdx < anchorCum.lastIndex && anchorCum[anchorIdx] < mid) {
        anchorIdx += 1
      }
      out[anchorIdx].add(units[i])
      accU += w
    }
    return out
  }

  private fun resolveVadAnchorsFromOfflineBuffer(segmentationBufferId: String): List<VadaAnchor> {
    val anchorEntry = SegmentPipelineRegistry.getOffline(segmentationBufferId)
      ?: throw SegmentPipelineException(
        SegmentErrorCodes.BUFFER_NOT_FOUND,
        "Offline segment buffer not found: $segmentationBufferId"
      )
    return anchorEntry
      .snapshotSegments(0, Int.MAX_VALUE)
      .filter { it.kind == "speech" && it.endSample >= it.startSample }
      .map { VadaAnchor(it.startSample, it.endSample) }
  }

  private fun writeAlignmentResult(
    promise: Promise,
    segmentOutId: String,
    outputEntry: com.sherpaonnx.segment.pipeline.OfflineSegmentEntry,
    records: List<SegmentRecord>,
  ) {
    outputEntry.populate(records)
    promise.resolve(
      com.facebook.react.bridge.Arguments.createMap().apply {
        putString("outputSegmentBufferId", segmentOutId)
        putInt("segmentsWritten", records.size)
      }
    )
  }

  fun alignOfflineTextToAudio(
    instanceId: String,
    textInBufferId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    mode: String,
    granularity: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    try {
      // The instance first (blank id, no usable engine: coded), as the audio and text checks follow.
      nativeCheckInstance(instanceId)
      // The audio input first (shared preflight: kind, existence, not empty), then the text.
      val audioId = audioInBufferId.trim()
      if (audioId.isEmpty()) {
        promise.reject(AlignmentErrorCodes.ERR_BUFFER_NOT_FOUND, "audioInBufferId is required")
        return
      }
      OfflineRun.preflight(OfflineRun.ALIGNMENT, audioId)
      // Kotlin reads numSamples/sampleRate here: the anchors and options are validated before the native run.
      val audioEntry = PipelineAudioRegistry.getOffline(audioId)
      if (audioEntry == null) {
        // Released between the preflight and here.
        promise.reject(
          AlignmentErrorCodes.ERR_BUFFER_NOT_FOUND,
          "Offline audio buffer not found: $audioId",
        )
        return
      }

      val textId = textInBufferId.trim()
      if (textId.isEmpty()) {
        promise.reject(AlignmentErrorCodes.ERR_BUFFER_NOT_FOUND, "textInBufferId is required")
        return
      }
      if (!textId.startsWith("txt_off_")) {
        promise.reject(
          AlignmentErrorCodes.ERR_BUFFER_KIND_MISMATCH,
          "Expected offline text buffer (txt_off_*), got: $textInBufferId",
        )
        return
      }

      val textEntry = TextPipelineRegistry.getOffline(textId)
      if (textEntry == null) {
        if (TextPipelineRegistry.getLive(textId) != null) {
          promise.reject(
            AlignmentErrorCodes.ERR_BUFFER_KIND_MISMATCH,
            "Expected offline text buffer (txt_off_*), got live buffer: $textInBufferId",
          )
        } else {
          promise.reject(
            AlignmentErrorCodes.ERR_BUFFER_NOT_FOUND,
            "Offline text buffer not found: $textId",
          )
        }
        return
      }

      if (!textEntry.populated || textEntry.utf16Length <= 0) {
        promise.reject(
          AlignmentErrorCodes.ERR_BUFFER_EMPTY,
          "Offline text buffer is empty or not populated: $textInBufferId",
        )
        return
      }

      val segmentOutId = segmentOutBufferId.trim()
      if (segmentOutId.isEmpty()) {
        promise.reject(
          SegmentErrorCodes.INVALID_ARGUMENT,
          "segmentOutBufferId is required"
        )
        return
      }
      if (!segmentOutId.startsWith("seg_off_")) {
        promise.reject(
          SegmentErrorCodes.BUFFER_KIND_MISMATCH,
          "Expected offline segment buffer (seg_off_*), got: $segmentOutBufferId"
        )
        return
      }
      val outputEntry = SegmentPipelineRegistry.getOffline(segmentOutId)
      if (outputEntry == null) {
        promise.reject(
          SegmentErrorCodes.BUFFER_NOT_FOUND,
          "Offline segment buffer not found: $segmentOutBufferId"
        )
        return
      }
      // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise).
      OfflineRun.preflight(OfflineRun.ALIGNMENT, "", segmentOutBufferId = segmentOutId)

      val normalizedMode = AlignmentOptionParsers.normalizeMode(mode)
      val normalizedGranularity = AlignmentOptionParsers.normalizeGranularity(granularity)
      if (normalizedMode == "vad" && normalizedGranularity == "character") {
        promise.reject(
          SegmentErrorCodes.INVALID_ARGUMENT,
          "mode=vad supports only sentence or word granularity"
        )
        return
      }
      val raw = when (normalizedMode) {
        "proportional" -> nativeAlignProportional(
          instanceId,
          "",
          audioEntry.numSamples,
          audioEntry.sampleRate,
          normalizedGranularity,
          textId,
        )

        "estimated" -> {
          val estimatedRate = AlignmentOptionParsers.parseEstimatedSampleRate(options, audioEntry.sampleRate)
          val counts = AlignmentOptionParsers.parseSegmentSampleCounts(options)
          nativeAlignEstimated(
            instanceId,
            "",
            counts,
            estimatedRate,
            normalizedGranularity,
            textId,
          )
        }

        "accurate" -> {
          nativeAlignAccurateFromBuffer(
            instanceId,
            "",
            audioInBufferId,
            -1,
            -1,
            audioEntry.sampleRate,
            normalizedGranularity,
            textId,
          )
        }

        "vad" -> {
          val segmentationBufferId = AlignmentOptionParsers.parseSegmentationBufferId(options)
          if (!segmentationBufferId.startsWith("seg_off_")) {
            promise.reject(
              SegmentErrorCodes.BUFFER_KIND_MISMATCH,
              "Expected offline segment buffer (seg_off_*), got: $segmentationBufferId"
            )
            return
          }
          val anchors = resolveVadAnchorsFromOfflineBuffer(segmentationBufferId)
          if (anchors.isEmpty()) {
            writeAlignmentResult(promise, segmentOutId, outputEntry, emptyList())
            return
          }
          val textForUnits =
            com.sherpaonnx.text.pipeline.TextBufferNative.nativeReadOfflineText(textId).orEmpty()
          val units = splitTextUnits(textForUnits, normalizedGranularity)
          val mapped = mapUnitsToAnchorsMonotonicWeight(units, anchors)
          val records = mutableListOf<SegmentRecord>()
          for (i in anchors.indices) {
            val unitGroup = mapped[i]
            if (unitGroup.isEmpty()) continue
            val joined = if (normalizedGranularity == "word") {
              unitGroup.joinToString(" ")
            } else {
              unitGroup.joinToString(" ")
            }.trim()
            if (joined.isEmpty()) continue
            val anchor = anchors[i]
            val durationUs =
              SegmentRecord.framesToUs((anchor.endSample - anchor.startSample).toLong(), audioEntry.sampleRate)
            val tokenMetadata = JSONObject().apply {
              put("mappingStrategy", "vadMonotonicWeightDP")
              put("textUnitCount", units.size)
              put("vadAnchorCount", anchors.size)
              put("mappedUnitCount", unitGroup.size)
              put("unmappedVadAnchorCount", mapped.count { it.isEmpty() })
            }
            records.add(
              SegmentRecord(
                id = "seg_align_vad_${i}_${anchor.startSample}_${anchor.endSample}",
                kind = "alignment",
                sourceAudioBufferId = audioId,
                startSample = anchor.startSample,
                endSample = anchor.endSample,
                sampleRate = audioEntry.sampleRate,
                durationUs = durationUs,
                payloadJson = JSONObject().apply {
                  put("text", joined)
                  put("timingMode", "vad")
                  put("granularity", normalizedGranularity)
                  put("tokenMetadata", tokenMetadata)
                }.toString(),
              )
            )
          }
          writeAlignmentResult(promise, segmentOutId, outputEntry, records)
          return
        }

        else -> throw IllegalArgumentException("Unsupported alignment mode: $normalizedMode")
      }
      val (subtitleItems, timingModeRaw) = AlignmentResultMapper.parseSubtitleItems(raw)
      val timingMode = when (timingModeRaw.trim().lowercase()) {
        "aligned" -> "accurate"
        "proportional", "estimated", "accurate", "vad" -> timingModeRaw.trim().lowercase()
        else -> normalizedMode
      }
      val records = subtitleItems.mapIndexed { index, item ->
        val startSample = (item.startSec * audioEntry.sampleRate.toDouble())
          .roundToInt()
          .coerceAtLeast(0)
        val endSample = (item.endSec * audioEntry.sampleRate.toDouble())
          .roundToInt()
          .coerceAtLeast(startSample)
        val durationUs =
                  SegmentRecord.framesToUs((endSample - startSample).toLong(), audioEntry.sampleRate)
        SegmentRecord(
          id = "seg_align_${index}_${startSample}_$endSample",
          kind = "alignment",
          sourceAudioBufferId = audioId,
          startSample = startSample,
          endSample = endSample,
          sampleRate = audioEntry.sampleRate,
          durationUs = durationUs,
          payloadJson = JSONObject().apply {
            put("text", item.text)
            put("timingMode", timingMode)
            put("granularity", normalizedGranularity)
          }.toString(),
        )
      }
      outputEntry.populate(records)
      promise.resolve(
        com.facebook.react.bridge.Arguments.createMap().apply {
          putString("outputSegmentBufferId", segmentOutId)
          putInt("segmentsWritten", records.size)
        }
      )
    } catch (e: SegmentPipelineException) {
      promise.reject(e.code, e.message, e)
    } catch (e: NativeCodedException) {
      // The native run's own code (a gone engine, a missing or empty buffer, an engine or
      // provider failure); ALIGNMENT_PROVIDER_FAILED carries userInfo.provider.
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
      promise.reject(
        AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
        OfflineOomError.message("alignment"),
        e
      )
    } catch (e: Exception) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_FAILED: ${e.message}", e)
      // A provider failure keeps ALIGNMENT_PROVIDER_FAILED with userInfo.provider.
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(AlignmentErrorCodes.ERR_ALIGNMENT, e.message ?: "Alignment failed", e)
    }
  }

  private data class OfflinePcmSpan(
    val bufferId: String,
    val startSample: Int,
    val endSampleExclusive: Int,
  )

  private fun resolveOfflinePcmSpan(
    pcm: ReadableMap,
    sampleRate: Int,
  ): OfflinePcmSpan {
    val descriptor = AlignmentOptionParsers.parsePcmSliceDescriptor(pcm)
    // Kotlin reads the rate and length to validate the slice before the native run.
    val entry = PipelineAudioRegistry.getOffline(descriptor.audioBufferId)
      ?: throw NativeCodedException(
        AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE,
        "offline audio buffer not found: ${descriptor.audioBufferId}",
      )

    if (entry.sampleRate != sampleRate) {
      throw NativeCodedException(
        AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE,
        "sampleRate mismatch for pcm slice.",
      )
    }

    val endExclusive = descriptor.startSample + descriptor.sampleCount
    if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 || endExclusive > entry.numSamples) {
      throw NativeCodedException(
        AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE,
        "pcm slice must be within offline buffer bounds.",
      )
    }
    return OfflinePcmSpan(descriptor.audioBufferId, descriptor.startSample, endExclusive)
  }

  fun alignAccurateFromPcm(
    instanceId: String,
    text: String,
    pcm: ReadableMap,
    sampleRate: Double,
    granularity: String,
    language: String?,
    promise: Promise,
  ) {
    try {
      // The instance first (blank id, no usable engine: coded), then the argument checks.
      nativeCheckInstance(instanceId)
      val normalizedText = text.trim()
      if (normalizedText.isEmpty()) {
        promise.reject(
          AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED,
          "text must not be empty.",
        )
        return
      }

      val normalizedSampleRate = sampleRate.toInt()
      if (!sampleRate.isFinite() || normalizedSampleRate <= 0) {
        promise.reject(
          AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED,
          "sampleRate must be positive.",
        )
        return
      }

      val normalizedGranularity = AlignmentOptionParsers.normalizeGranularity(granularity)
      val span = resolveOfflinePcmSpan(pcm, normalizedSampleRate)
      val raw = nativeAlignAccurateFromBuffer(
        instanceId,
        normalizedText,
        span.bufferId,
        span.startSample,
        span.endSampleExclusive,
        normalizedSampleRate,
        normalizedGranularity,
        null,
      )
      promise.resolve(AlignmentResultMapper.alignmentResultToWritable(raw))
    } catch (e: NativeCodedException) {
      // The native run's own code (a gone engine, a missing or empty buffer, an engine or
      // provider failure); ALIGNMENT_PROVIDER_FAILED carries userInfo.provider.
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
      promise.reject(
        AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
        OfflineOomError.message("alignment"),
        e,
      )
    } catch (e: Exception) {
      // A run that failed off cpu: ALIGNMENT_PROVIDER_FAILED with userInfo.provider.
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      // Coded failures were rejected above with their own code.
      val code = AlignmentErrorCodes.ERR_NATIVE_UNKNOWN
      val message = (e.message ?: "Native accurate alignment failed").trim()
      Log.e(AlignmentErrorCodes.TAG, message, e)
      promise.reject(code, message, e)
    }
  }

  fun alignAccurateForcedCtcFromPcm(
    instanceId: String,
    windowText: String,
    pcm: ReadableMap,
    sampleRate: Double,
    granularity: String,
    language: String?,
    promise: Promise,
  ) {
    try {
      nativeCheckInstance(instanceId)
      val normalizedWindowText = windowText.trim()
      if (normalizedWindowText.isEmpty()) {
        promise.reject(
          AlignmentErrorCodes.ERR_FORCED_CTC_FAILED,
          "windowText must not be empty.",
        )
        return
      }

      val normalizedSampleRate = sampleRate.toInt()
      if (!sampleRate.isFinite() || normalizedSampleRate <= 0) {
        promise.reject(
          AlignmentErrorCodes.ERR_FORCED_CTC_FAILED,
          "sampleRate must be positive.",
        )
        return
      }

      val normalizedGranularity = AlignmentOptionParsers
        .normalizeGranularity(granularity)
        .let { if (it == "character") "word" else it }

      val span = resolveOfflinePcmSpan(pcm, normalizedSampleRate)
      val raw = nativeAlignAccurateForcedCtcFromBuffer(
        instanceId,
        normalizedWindowText,
        span.bufferId,
        span.startSample,
        span.endSampleExclusive,
        normalizedSampleRate,
        normalizedGranularity,
        language?.trim().orEmpty(),
      )
      promise.resolve(AlignmentResultMapper.forcedCtcResultToWritable(raw))
    } catch (e: NativeCodedException) {
      // The native run's own code (a gone engine, a missing or empty buffer, an engine or
      // provider failure); ALIGNMENT_PROVIDER_FAILED carries userInfo.provider.
      rejectCoded(promise, e)
    } catch (e: OutOfMemoryError) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
      promise.reject(
        AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
        OfflineOomError.message("alignment"),
        e,
      )
    } catch (e: Exception) {
      // A run that failed off cpu: ALIGNMENT_PROVIDER_FAILED with userInfo.provider.
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      // Coded failures were rejected above with their own code.
      val code = AlignmentErrorCodes.ERR_NATIVE_UNKNOWN
      val message = (e.message ?: "Forced CTC alignment failed").trim()
      Log.e(AlignmentErrorCodes.TAG, message, e)
      promise.reject(code, message, e)
    }
  }

  companion object {
    /**
     * The whole init in one call: the shared C++ resolves the options (envelope, rows, kind,
     * detect or validate), re-inits the id in the engine registry and answers success with the
     * model facts, or `code` and `error`, with the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** Throws coded `ALIGNMENT_INVALID_ARGUMENT` / `ALIGNMENT_INSTANCE_NOT_FOUND` without a usable engine. */
    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    /** Destroy, deferred-free: never waits, never busy. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()

    @JvmStatic
    private external fun nativeAlignProportional(
      instanceId: String,
      text: String,
      totalSamples: Int,
      sampleRate: Int,
      granularity: String,
      textBufferId: String?,
    ): HashMap<String, Any>

    @JvmStatic
    private external fun nativeAlignEstimated(
      instanceId: String,
      text: String,
      segmentSampleCounts: IntArray,
      sampleRate: Int,
      granularity: String,
      textBufferId: String?,
    ): HashMap<String, Any>

    @JvmStatic
    private external fun nativeAlignAccurateFromBuffer(
      instanceId: String,
      text: String,
      bufferId: String,
      startSample: Int,
      endSampleExclusive: Int,
      sampleRate: Int,
      granularity: String,
      textBufferId: String?,
    ): HashMap<String, Any>

    @JvmStatic
    private external fun nativeAlignAccurateForcedCtcFromBuffer(
      instanceId: String,
      windowText: String,
      bufferId: String,
      startSample: Int,
      endSampleExclusive: Int,
      sampleRate: Int,
      granularity: String,
      language: String,
    ): HashMap<String, Any>
  }
}
