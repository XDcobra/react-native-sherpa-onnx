package com.sherpaonnx.alignment.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.alignment.core.AlignmentErrorCodes
import com.sherpaonnx.alignment.core.AlignmentOptionParsers
import com.sherpaonnx.alignment.core.AlignmentPromiseUtils
import com.sherpaonnx.alignment.core.AlignmentResultMapper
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
import java.util.concurrent.ConcurrentHashMap
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors
import java.util.concurrent.RejectedExecutionException
import kotlin.math.roundToInt

internal class SherpaOnnxAlignmentHelper {
  /**
   * One alignment engine: its own single-thread executor serialises its calls in call order
   * (calls of different engines run in parallel, like the iOS per-instance queue). The model
   * (the ONNX Runtime session) lives in C++, keyed by the same instance id; every native call
   * holds its own reference to it, so destroying the engine never has to wait for a call.
   */
  private class Instance(val executor: ExecutorService)

  private val instances = ConcurrentHashMap<String, Instance>()

  // Set when the module is invalidated: an init that is still inside its native create when
  // [shutdown] runs sees it afterwards and frees what it registered.
  @Volatile private var shutDown = false

  fun shutdown() {
    shutDown = true
    val ids = instances.keys.toList()
    for (id in ids) {
      val instance = instances.remove(id) ?: continue
      instance.executor.shutdownNow()
      freeNativeSession(id)
    }
  }

  private fun freeNativeSession(instanceId: String) {
    try {
      nativeDestroyAlignment(instanceId)
    } catch (e: Throwable) {
      Log.w(AlignmentErrorCodes.TAG, "nativeDestroyAlignment failed: ${e.message}")
    }
  }

  // One named daemon thread per engine, created with its first call. The kernel keeps 15
  // characters of a thread name, so the name is short and ends in the engine's counter
  // (`alignment_<token>_<n>`): native thread lists tell engines apart.
  private fun newExecutor(instanceId: String): ExecutorService =
    Executors.newSingleThreadExecutor { r ->
      Thread(r, "sherpa-al-${instanceId.substringAfterLast('_')}").apply { isDaemon = true }
    }

  // Registers the engine; with a model path it builds the engine's session and throws when that
  // fails. `providerOut` is filled on success and on failure: [0] the execution provider, [1]
  // the attempt report (JSON; "" when the creation failed before its attempt list).
  private external fun nativeCreateAlignment(
    instanceId: String,
    modelPath: String,
    vocabPath: String,
    provider: String,
    numThreads: Int,
    providerOut: Array<String?>,
  )

  private external fun nativeDestroyAlignment(instanceId: String)

  private external fun nativeAlignProportional(
    text: String,
    totalSamples: Int,
    sampleRate: Int,
    granularity: String,
    textBufferId: String?,
  ): HashMap<String, Any>

  private external fun nativeAlignEstimated(
    text: String,
    segmentSampleCounts: IntArray,
    sampleRate: Int,
    granularity: String,
    textBufferId: String?,
  ): HashMap<String, Any>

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

  fun initializeAlignment(instanceId: String, options: ReadableMap, promise: Promise) {
    val providerOut = arrayOfNulls<String>(2)
    try {
      if (instanceId.isBlank() || instances.containsKey(instanceId)) {
        promise.reject(
          AlignmentErrorCodes.ERR_INVALID_ARGUMENT,
          "instanceId must be new and not empty: $instanceId",
        )
        return
      }
      val modelPath = AlignmentOptionParsers.parseOptionalString(options, "modelPath")
      val vocabPath = AlignmentOptionParsers.parseOptionalString(options, "vocabPath")
      val provider = AlignmentOptionParsers.parseAlignmentProvider(options)
      val numThreads = AlignmentOptionParsers.parseAlignmentNumThreads(options)
      if (shutDown) {
        // No provider attempt was made: an empty attempts list, like the other init rejections.
        ProviderErrors.rejectInitFromReport(
          promise, "", AlignmentErrorCodes.ERR_INIT_FAILED, "module is shutting down",
        )
        return
      }
      nativeCreateAlignment(instanceId, modelPath, vocabPath, provider, numThreads, providerOut)
      // The native session is registered now and JS knows nothing of it yet: whatever fails
      // before the engine is registered here (and, after that, before the promise resolves)
      // must free it, or nothing ever can.
      val result = try {
        val map = com.facebook.react.bridge.Arguments.createMap().apply {
          putString("instanceId", instanceId)
          putBoolean("hasModel", modelPath.isNotEmpty())
          if (modelPath.isNotEmpty()) {
            putString("executionProvider", providerOut[0] ?: "cpu")
            ProviderErrors.putProviderAttempts(this, providerOut[1].orEmpty())
          }
        }
        instances[instanceId] = Instance(newExecutor(instanceId))
        // shutdown() ran (or runs) while this init was inside the native create.
        if (shutDown) throw IllegalStateException("module is shutting down")
        map
      } catch (t: Throwable) {
        instances.remove(instanceId)?.executor?.shutdownNow()
        freeNativeSession(instanceId)
        throw t
      }
      promise.resolve(result)
    } catch (e: NativeOutOfMemoryException) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
      ProviderErrors.rejectOutOfMemory(
        promise,
        AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
        e.message,
        providerOut[1].orEmpty(),
        e,
      )
    } catch (e: OutOfMemoryError) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
      ProviderErrors.rejectOutOfMemory(
        promise,
        AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
        OfflineOomError.message("alignment"),
        providerOut[1].orEmpty(),
        e,
      )
    } catch (e: Exception) {
      Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_INIT_FAILED: ${e.message}", e)
      val message = (e.message ?: "Alignment engine init failed").trim()
      if (message.startsWith(AlignmentErrorCodes.ERR_OPTIONS_INVALID)) {
        // A rejected option is not an init attempt: no attempts, no provider.
        ProviderErrors.rejectInitFromReport(
          promise, null, AlignmentErrorCodes.ERR_OPTIONS_INVALID, message, e,
        )
      } else {
        ProviderErrors.rejectInitFromReport(
          promise, providerOut[1].orEmpty(), AlignmentErrorCodes.ERR_INIT_FAILED, message, e,
        )
      }
    }
  }

  /**
   * Frees the engine's model at once: a native call that runs keeps its own reference and
   * finishes on it (the memory goes when it returns), calls that have not started reject with
   * `ALIGNMENT_DESTROYED`. The JS engine waits for its own calls before it calls this.
   */
  fun destroyAlignment(instanceId: String, promise: Promise) {
    val instance = instances.remove(instanceId)
    if (instance != null) {
      instance.executor.shutdown()
      freeNativeSession(instanceId)
    }
    promise.resolve(null)
  }

  // Runs `block` on the engine's executor. An engine that is gone (or goes while the call waits
  // in the queue) rejects with ALIGNMENT_DESTROYED.
  private fun runOnInstance(instanceId: String, promise: Promise, block: () -> Unit) {
    val instance = instances[instanceId]
    if (instance == null) {
      rejectDestroyed(promise, instanceId)
      return
    }
    try {
      instance.executor.execute {
        if (instances[instanceId] !== instance) {
          rejectDestroyed(promise, instanceId)
          return@execute
        }
        block()
      }
    } catch (_: RejectedExecutionException) {
      rejectDestroyed(promise, instanceId)
    }
  }

  private fun rejectDestroyed(promise: Promise, instanceId: String) {
    promise.reject(
      AlignmentErrorCodes.ERR_DESTROYED,
      "${AlignmentErrorCodes.ERR_DESTROYED}: the alignment engine has been destroyed: $instanceId",
    )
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
    runOnInstance(instanceId, promise) {
      try {
        val textId = textInBufferId.trim()
        if (textId.isEmpty()) {
          promise.reject(AlignmentErrorCodes.ERR_TEXT_NOT_FOUND, "textInBufferId is required")
          return@runOnInstance
        }
        if (!textId.startsWith("txt_off_")) {
          promise.reject(
            AlignmentErrorCodes.ERR_TEXT_KIND_MISMATCH,
            "Expected offline text buffer (txt_off_*), got: $textInBufferId",
          )
          return@runOnInstance
        }

        val textEntry = TextPipelineRegistry.getOffline(textId)
        if (textEntry == null) {
          if (TextPipelineRegistry.getLive(textId) != null) {
            promise.reject(
              AlignmentErrorCodes.ERR_TEXT_KIND_MISMATCH,
              "Expected offline text buffer (txt_off_*), got live buffer: $textInBufferId",
            )
          } else {
            promise.reject(
              AlignmentErrorCodes.ERR_TEXT_NOT_FOUND,
              "Offline text buffer not found: $textId",
            )
          }
          return@runOnInstance
        }

        if (!textEntry.populated || textEntry.utf16Length <= 0) {
          promise.reject(
            AlignmentErrorCodes.ERR_TEXT_EMPTY,
            "Offline text buffer is empty or not populated: $textInBufferId",
          )
          return@runOnInstance
        }

        val audioId = audioInBufferId.trim()
        if (audioId.isEmpty()) {
          promise.reject(AlignmentErrorCodes.ERR_AUDIO_NOT_FOUND, "audioInBufferId is required")
          return@runOnInstance
        }
        if (!audioId.startsWith("off_")) {
          promise.reject(
            AlignmentErrorCodes.ERR_AUDIO_KIND_MISMATCH,
            "Expected offline audio buffer (off_*), got: $audioInBufferId",
          )
          return@runOnInstance
        }

        val audioEntry = PipelineAudioRegistry.getOffline(audioId)
        if (audioEntry == null) {
          if (PipelineAudioRegistry.getLive(audioId) != null) {
            promise.reject(
              AlignmentErrorCodes.ERR_AUDIO_KIND_MISMATCH,
              "Expected offline audio buffer (off_*), got live buffer: $audioInBufferId",
            )
          } else {
            promise.reject(
              AlignmentErrorCodes.ERR_AUDIO_NOT_FOUND,
              "Offline audio buffer not found: $audioId",
            )
          }
          return@runOnInstance
        }

        if (audioEntry.sampleRate <= 0 || audioEntry.numSamples <= 0) {
          promise.reject(
            AlignmentErrorCodes.ERR_AUDIO_EMPTY,
            "Offline audio buffer is empty: $audioInBufferId",
          )
          return@runOnInstance
        }

        val segmentOutId = segmentOutBufferId.trim()
        if (segmentOutId.isEmpty()) {
          promise.reject(
            SegmentErrorCodes.INVALID_ARGUMENT,
            "segmentOutBufferId is required"
          )
          return@runOnInstance
        }
        if (!segmentOutId.startsWith("seg_off_")) {
          promise.reject(
            SegmentErrorCodes.BUFFER_KIND_MISMATCH,
            "Expected offline segment buffer (seg_off_*), got: $segmentOutBufferId"
          )
          return@runOnInstance
        }
        val outputEntry = SegmentPipelineRegistry.getOffline(segmentOutId)
        if (outputEntry == null) {
          promise.reject(
            SegmentErrorCodes.BUFFER_NOT_FOUND,
            "Offline segment buffer not found: $segmentOutBufferId"
          )
          return@runOnInstance
        }

        val normalizedMode = AlignmentOptionParsers.normalizeMode(mode)
        val normalizedGranularity = AlignmentOptionParsers.normalizeGranularity(granularity)
        if (normalizedMode == "vad" && normalizedGranularity == "character") {
          promise.reject(
            SegmentErrorCodes.INVALID_ARGUMENT,
            "mode=vad supports only sentence or word granularity"
          )
          return@runOnInstance
        }
        val raw = when (normalizedMode) {
          "proportional" -> nativeAlignProportional(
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
              "",
              counts,
              estimatedRate,
              normalizedGranularity,
              textId,
            )
          }

          "accurate" -> {
            if (audioEntry.numSamples <= 0) {
              promise.reject(
                AlignmentErrorCodes.ERR_AUDIO_EMPTY,
                "Offline audio buffer is empty: $audioInBufferId",
              )
              return@runOnInstance
            }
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
              return@runOnInstance
            }
            val anchors = resolveVadAnchorsFromOfflineBuffer(segmentationBufferId)
            if (anchors.isEmpty()) {
              writeAlignmentResult(promise, segmentOutId, outputEntry, emptyList())
              return@runOnInstance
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
            return@runOnInstance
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
        ProviderErrors.reject(promise, e.code, e.message ?: e.code, e)
      } catch (e: OutOfMemoryError) {
        Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
        promise.reject(
          AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
          OfflineOomError.message("alignment"),
          e
        )
      } catch (e: Exception) {
        Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_FAILED: ${e.message}", e)
        AlignmentPromiseUtils.rejectWithEmbeddedCode(
          promise,
          AlignmentErrorCodes.ERR_ALIGNMENT,
          e.message ?: "Alignment failed",
          e,
        )
      }
    }
  }

  private fun parseKnownAlignmentCode(message: String?): String? {
    val source = message?.trim().orEmpty()
    if (source.isEmpty()) {
      return null
    }
    val prefix = source.substringBefore(':').trim()
    return when (prefix) {
      AlignmentErrorCodes.ERR_MODEL_MISSING,
      AlignmentErrorCodes.ERR_DESTROYED,
      AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED,
      AlignmentErrorCodes.ERR_FORCED_CTC_FAILED,
      AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE,
      AlignmentErrorCodes.ERR_NATIVE_UNKNOWN,
      AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
      AlignmentErrorCodes.ERR_ALIGNMENT -> prefix
      else -> null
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
    val entry = PipelineAudioRegistry.getOffline(descriptor.audioBufferId)
      ?: throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: offline audio buffer not found: ${descriptor.audioBufferId}",
      )

    if (entry.sampleRate != sampleRate) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: sampleRate mismatch for pcm slice.",
      )
    }

    val endExclusive = descriptor.startSample + descriptor.sampleCount
    if (descriptor.startSample < 0 || descriptor.sampleCount <= 0 || endExclusive > entry.numSamples) {
      throw IllegalArgumentException(
        "${AlignmentErrorCodes.ERR_ANCHOR_OUT_OF_RANGE}: pcm slice must be within offline buffer bounds.",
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
    runOnInstance(instanceId, promise) {
      try {
        val normalizedText = text.trim()
        if (normalizedText.isEmpty()) {
          promise.reject(
            AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED,
            "${AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED}: text must not be empty.",
          )
          return@runOnInstance
        }

        val normalizedSampleRate = sampleRate.toInt()
        if (!sampleRate.isFinite() || normalizedSampleRate <= 0) {
          promise.reject(
            AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED,
            "${AlignmentErrorCodes.ERR_NATIVE_ACCURATE_FAILED}: sampleRate must be positive.",
          )
          return@runOnInstance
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
        ProviderErrors.reject(promise, e.code, e.message ?: e.code, e)
      } catch (e: OutOfMemoryError) {
        Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
        promise.reject(
          AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
          OfflineOomError.message("alignment"),
          e,
        )
      } catch (e: Exception) {
        // A run that failed off cpu: ALIGNMENT_PROVIDER_FAILED with userInfo.provider.
        if (ProviderErrors.rejectIfProviderFailure(promise, e)) return@runOnInstance
        val code = parseKnownAlignmentCode(e.message) ?: AlignmentErrorCodes.ERR_NATIVE_UNKNOWN
        val message = (e.message ?: "$code: Native accurate alignment failed").trim()
        Log.e(AlignmentErrorCodes.TAG, message, e)
        promise.reject(code, message, e)
      }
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
    runOnInstance(instanceId, promise) {
      try {
        val normalizedWindowText = windowText.trim()
        if (normalizedWindowText.isEmpty()) {
          promise.reject(
            AlignmentErrorCodes.ERR_FORCED_CTC_FAILED,
            "${AlignmentErrorCodes.ERR_FORCED_CTC_FAILED}: windowText must not be empty.",
          )
          return@runOnInstance
        }

        val normalizedSampleRate = sampleRate.toInt()
        if (!sampleRate.isFinite() || normalizedSampleRate <= 0) {
          promise.reject(
            AlignmentErrorCodes.ERR_FORCED_CTC_FAILED,
            "${AlignmentErrorCodes.ERR_FORCED_CTC_FAILED}: sampleRate must be positive.",
          )
          return@runOnInstance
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
        ProviderErrors.reject(promise, e.code, e.message ?: e.code, e)
      } catch (e: OutOfMemoryError) {
        Log.e(AlignmentErrorCodes.TAG, "ALIGNMENT_OUT_OF_MEMORY: ${e.message}", e)
        promise.reject(
          AlignmentErrorCodes.ALIGNMENT_OUT_OF_MEMORY,
          OfflineOomError.message("alignment"),
          e,
        )
      } catch (e: Exception) {
        // A run that failed off cpu: ALIGNMENT_PROVIDER_FAILED with userInfo.provider.
        if (ProviderErrors.rejectIfProviderFailure(promise, e)) return@runOnInstance
        val code = parseKnownAlignmentCode(e.message) ?: AlignmentErrorCodes.ERR_NATIVE_UNKNOWN
        val message = (e.message ?: "$code: forced CTC alignment failed").trim()
        Log.e(AlignmentErrorCodes.TAG, message, e)
        promise.reject(code, message, e)
      }
    }
  }
}
