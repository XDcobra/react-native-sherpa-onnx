package com.sherpaonnx.slid.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.os.SystemClock
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.slid.core.LanguageIdDebug
import com.sherpaonnx.slid.core.LanguageIdErrorCodes
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.livePipeline.InstancePipelines
import com.facebook.react.bridge.ReadableType

internal class SherpaOnnxLanguageIdHelper {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines()

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  /**
   * The instance first: throws [NativeCodedException] (`LANGUAGE_ID_INVALID_ARGUMENT` for a blank
   * id, `LANGUAGE_ID_INSTANCE_NOT_FOUND` for an id without a usable engine).
   */
  internal fun checkInstance(instanceId: String) = nativeCheckInstance(instanceId)

  /**
   * Compute for a live pipeline segment: one native lease per call, so a re-init or destroy of the
   * instance stops the pipeline first (the registry's quiesce step) and waits for the call that runs.
   */
  internal fun computeForLive(
    instanceId: String,
    samples: FloatArray,
    sampleRate: Int,
  ): String {
    @Suppress("UNCHECKED_CAST")
    val raw = nativeCompute(instanceId, samples, sampleRate) as? HashMap<String, Any>
      ?: throw IllegalStateException("nativeCompute returned null")
    val success = raw["success"] as? Boolean ?: false
    if (!success) {
      ProviderErrors.throwIfProviderFailure(raw)
      val err = raw["error"] as? String ?: "compute failed"
      NativeFailures.throwIfOutOfMemory(raw, err)
      (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
      throw IllegalStateException(err)
    }
    return (raw["lang"] as? String)?.trim().orEmpty()
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (slid/sherpa-onnx-language-id-init.h: envelope, rows, kind, detect or validate), re-inits the
   * id in the engine registry and names the code of a failure (the language id code row).
   */
  fun initializeLanguageId(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      .takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(LanguageIdErrorCodes.INIT_FAILED, "Language identification initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message =
          (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Failed to initialize language identification"
        Log.e(LanguageIdErrorCodes.TAG, "initializeLanguageId failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: LanguageIdErrorCodes.INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      ProviderErrors.putExecutionProvider(out, result)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e(LanguageIdErrorCodes.TAG, "Failed to initialize language identification", e)
      promise.reject(
        LanguageIdErrorCodes.INIT_FAILED,
        "Failed to initialize language identification: ${e.message}",
        e,
      )
    }
  }

  /** One native lease for the whole buffer read and compute call (coded failure when the engine is gone). */
  private fun computeLang(
    instanceId: String,
    bufferId: String,
    startSample: Int,
    endSampleExclusive: Int,
    sampleRate: Int,
    where: String,
  ): String {
    val opId = LanguageIdDebug.nextOpId()
    LanguageIdDebug.computeEnter(
      slidIdentity = instanceId.hashCode(),
      where = where,
      opId = opId,
      detail = "instanceId=$instanceId bufferId=$bufferId start=$startSample end=$endSampleExclusive sr=$sampleRate",
    )
    try {
      @Suppress("UNCHECKED_CAST")
      val raw = nativeComputeFromBuffer(instanceId, bufferId, startSample, endSampleExclusive)
        as? HashMap<String, Any>
        ?: throw IllegalStateException("nativeComputeFromBuffer returned null")
      val success = raw["success"] as? Boolean ?: false
      if (!success) {
        ProviderErrors.throwIfProviderFailure(raw)
        val err = raw["error"] as? String ?: "compute failed"
        NativeFailures.throwIfOutOfMemory(raw, err)
        (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
        throw IllegalStateException(err)
      }
      return (raw["lang"] as? String)?.trim().orEmpty()
    } finally {
      LanguageIdDebug.computeLeave(
        slidIdentity = instanceId.hashCode(),
        where = where,
        opId = opId,
        detail = "instanceId=$instanceId",
      )
    }
  }

  /**
   * The language of every span under ONE native lease (a destroy or re-init never lands between two
   * spans). A failed span throws like [computeLang]; the earlier spans' languages are dropped.
   */
  private fun computeLangs(
    instanceId: String,
    bufferId: String,
    starts: IntArray,
    ends: IntArray,
    where: String,
  ): List<String> {
    val opId = LanguageIdDebug.nextOpId()
    LanguageIdDebug.computeEnter(
      slidIdentity = instanceId.hashCode(),
      where = where,
      opId = opId,
      detail = "instanceId=$instanceId bufferId=$bufferId spans=${starts.size}",
    )
    try {
      @Suppress("UNCHECKED_CAST")
      val results = nativeComputeSpansFromBuffer(instanceId, bufferId, starts, ends)
        as? List<HashMap<String, Any>>
        ?: throw IllegalStateException("nativeComputeSpansFromBuffer returned null")
      val langs = ArrayList<String>(results.size)
      for (raw in results) {
        val success = raw["success"] as? Boolean ?: false
        if (!success) {
          ProviderErrors.throwIfProviderFailure(raw)
          val err = raw["error"] as? String ?: "compute failed"
          NativeFailures.throwIfOutOfMemory(raw, err)
          (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
          throw IllegalStateException(err)
        }
        langs.add((raw["lang"] as? String)?.trim().orEmpty())
      }
      check(langs.size == starts.size) { "nativeComputeSpansFromBuffer returned ${langs.size} of ${starts.size} spans" }
      return langs
    } finally {
      LanguageIdDebug.computeLeave(
        slidIdentity = instanceId.hashCode(),
        where = where,
        opId = opId,
        detail = "instanceId=$instanceId",
      )
    }
  }

  fun identifyLanguageOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    promise: Promise
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      checkInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }

    // One shared preflight (kind, existence, not empty), the same on both platforms.
    try {
      OfflineRun.preflight(OfflineRun.LANGUAGE_ID, audioBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioEntry = PipelineAudioRegistry.getOffline(audioBufferId)
    if (audioEntry == null) {
      // Released between the preflight and here.
      promise.reject(
        LanguageIdErrorCodes.BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioBufferId"
      )
      return
    }

    val hasStart = startSample != null
    val hasEnd = endSample != null
    if (hasStart != hasEnd) {
      promise.reject(
        LanguageIdErrorCodes.INVALID_ARGUMENT,
        "startSample and endSample must both be provided or both omitted"
      )
      return
    }

    run {
      try {
        val t0 = SystemClock.uptimeMillis()
        val sampleRate = audioEntry.sampleRate
        val start: Int
        val end: Int
        val frameCount: Int
        if (!hasStart) {
          start = -1
          end = -1
          frameCount = audioEntry.numSamples
        } else {
          start = kotlin.math.floor(startSample!!).toInt().coerceAtLeast(0)
          val endRaw = kotlin.math.floor(endSample!!).toInt().coerceAtLeast(start)
          end = endRaw.coerceAtMost(audioEntry.numSamples)
          frameCount = (end - start).coerceAtLeast(0)
          if (frameCount == 0) {
            val result = Arguments.createMap()
            result.putString("lang", "")
            result.putDouble("audioDurationUs", 0.0)
            result.putDouble("elapsedMs", 0.0)
            promise.resolve(result)
            return@run
          }
        }
        val audioDurationUs =
          com.sherpaonnx.segment.pipeline.SegmentRecord.framesToUs(frameCount.toLong(), sampleRate)

        val lang = computeLang(instanceId, audioBufferId, start, end, sampleRate, "offline.identify")
        val elapsedMs = (SystemClock.uptimeMillis() - t0).toDouble()

        val result = Arguments.createMap()
        result.putString("lang", lang)
        result.putDouble("audioDurationUs", audioDurationUs.toDouble())
        result.putDouble("elapsedMs", elapsedMs)
        promise.resolve(result)
      } catch (e: OutOfMemoryError) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM during language identification", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.message("spoken-language-identification"),
          e
        )
      } catch (e: NativeOutOfMemoryException) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM during language identification (native): ${e.message}", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.message("spoken-language-identification", e.message),
          e
        )
      } catch (e: NativeCodedException) {
        // A gone instance, or the audio buffer itself (missing, file changed in place, bad range).
        rejectCoded(promise, e)
      } catch (e: Exception) {
        Log.e(LanguageIdErrorCodes.TAG, "Language identification failed", e)
        if (ProviderErrors.rejectIfProviderFailure(promise, e)) {
          // rejected with LANGUAGE_ID_PROVIDER_FAILED
        } else {
          promise.reject(
            LanguageIdErrorCodes.IDENTIFY_FAILED,
            "Language identification failed: ${e.message}",
            e
          )
        }
      }
    }
  }

  fun labelLanguageIdOfflineSegments(
    instanceId: String,
    audioInId: String,
    segmentsInId: String,
    segmentsOutId: String,
    promise: Promise
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      checkInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }

    // One shared preflight (kind, existence, not empty), the same on both platforms.
    try {
      OfflineRun.preflight(OfflineRun.LANGUAGE_ID, audioInId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audioInEntry = PipelineAudioRegistry.getOffline(audioInId)
    if (audioInEntry == null) {
      // Released between the preflight and here.
      promise.reject(
        LanguageIdErrorCodes.BUFFER_NOT_FOUND,
        "Offline audio buffer not found: $audioInId"
      )
      return
    }

    if (segmentsInId.isBlank() || !segmentsInId.startsWith("seg_off_")) {
      promise.reject(
        LanguageIdErrorCodes.INVALID_ARGUMENT,
        "Expected offline segment buffer (seg_off_*) for segmentsIn, got: $segmentsInId"
      )
      return
    }
    val segmentsInEntry = SegmentPipelineRegistry.getOffline(segmentsInId)
    if (segmentsInEntry == null) {
      promise.reject(
        LanguageIdErrorCodes.BUFFER_NOT_FOUND,
        "Offline segment buffer not found: $segmentsInId"
      )
      return
    }

    if (segmentsOutId.isBlank() || !segmentsOutId.startsWith("seg_off_")) {
      promise.reject(
        LanguageIdErrorCodes.INVALID_ARGUMENT,
        "Expected offline segment buffer (seg_off_*) for segmentsOut, got: $segmentsOutId"
      )
      return
    }
    val segmentsOutEntry = SegmentPipelineRegistry.getOffline(segmentsOutId)
    if (segmentsOutEntry == null) {
      promise.reject(
        LanguageIdErrorCodes.BUFFER_NOT_FOUND,
        "Offline segment buffer not found: $segmentsOutId"
      )
      return
    }
    // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise).
    try {
      OfflineRun.preflight(OfflineRun.LANGUAGE_ID, "", segmentOutBufferId = segmentsOutId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }

    run {
      try {
        val sampleRate = audioInEntry.sampleRate
        val allSegments = segmentsInEntry.snapshotSegments()
        val speechSpans = allSegments.filter { it.kind == "speech" && it.endSample > it.startSample }

        if (speechSpans.isEmpty()) {
          segmentsOutEntry.populate(emptyList())
          val emptyResult = Arguments.createMap()
          emptyResult.putInt("labeledCount", 0)
          emptyResult.putString("dominantLanguage", "")
          emptyResult.putMap("distribution", Arguments.createMap())
          emptyResult.putArray("switches", Arguments.createArray())
          emptyResult.putArray("segments", Arguments.createArray())
          promise.resolve(emptyResult)
          return@run
        }

        // One native call labels every span under one lease.
        val spanStarts = IntArray(speechSpans.size) { speechSpans[it].startSample.coerceAtLeast(0) }
        val spanEnds = IntArray(speechSpans.size) { speechSpans[it].endSample.coerceAtMost(audioInEntry.numSamples) }
        val langs = computeLangs(instanceId, audioInId, spanStarts, spanEnds, "offline.label")

        val records = ArrayList<SegmentRecord>(speechSpans.size)
        val segmentsArray = Arguments.createArray()
        val switchesArray = Arguments.createArray()
        val durationByLang = HashMap<String, Double>()
        var totalSpeechDurationUs = 0.0
        var previousLang: String? = null

        for (i in speechSpans.indices) {
          val span = speechSpans[i]
          val lang = langs[i]

          val durationUs = if (span.durationUs > 0L) span.durationUs else {
            SegmentRecord.framesToUs((span.endSample - span.startSample).toLong(), sampleRate)
          }
          val startUs = SegmentRecord.framesToUs(span.startSample.toLong(), sampleRate)
          val endUs = SegmentRecord.framesToUs(span.endSample.toLong(), sampleRate)

          records.add(
            SegmentRecord(
              id = span.id,
              kind = "speech",
              sourceAudioBufferId = audioInId,
              startSample = span.startSample,
              endSample = span.endSample,
              sampleRate = span.sampleRate,
              durationUs = durationUs,
              confidence = span.confidence,
              payloadJson = "{\"source\":\"languageId\",\"lang\":\"$lang\"}"
            )
          )

          val segMap = Arguments.createMap()
          segMap.putInt("segmentIndex", i)
          segMap.putDouble("startUs", startUs.toDouble())
          segMap.putDouble("endUs", endUs.toDouble())
          segMap.putDouble("durationUs", durationUs.toDouble())
          segMap.putString("lang", lang)
          segmentsArray.pushMap(segMap)

          if (lang.isNotEmpty()) {
            val dur = durationUs.toDouble()
            durationByLang[lang] = (durationByLang[lang] ?: 0.0) + dur
            totalSpeechDurationUs += dur

            if (previousLang == null || lang != previousLang) {
              val switchMap = Arguments.createMap()
              switchMap.putDouble("atUs", startUs.toDouble())
              if (previousLang == null) {
                switchMap.putNull("from")
              } else {
                switchMap.putString("from", previousLang)
              }
              switchMap.putString("to", lang)
              switchMap.putInt("segmentIndex", i)
              switchesArray.pushMap(switchMap)
              previousLang = lang
            }
          }
        }

        segmentsOutEntry.populate(records)

        var dominantLanguage = ""
        var maxDuration = -1.0
        val distMap = Arguments.createMap()
        if (totalSpeechDurationUs > 0) {
          for ((l, dur) in durationByLang) {
            if (dur > maxDuration) {
              maxDuration = dur
              dominantLanguage = l
            }
            val fraction = Math.round((dur / totalSpeechDurationUs) * 10000.0) / 10000.0
            distMap.putDouble(l, fraction)
          }
        }

        val result = Arguments.createMap()
        result.putInt("labeledCount", records.size)
        result.putString("dominantLanguage", dominantLanguage)
        result.putMap("distribution", distMap)
        result.putArray("switches", switchesArray)
        result.putArray("segments", segmentsArray)
        promise.resolve(result)
      } catch (e: OutOfMemoryError) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM during language identification labeling", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.message("spoken-language-identification"),
          e
        )
      } catch (e: NativeOutOfMemoryException) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM during language identification labeling (native): ${e.message}", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.message("spoken-language-identification", e.message),
          e
        )
      } catch (e: NativeCodedException) {
        // A gone instance, or the audio buffer itself (missing, file changed in place, bad range).
        rejectCoded(promise, e)
      } catch (e: Exception) {
        Log.e(LanguageIdErrorCodes.TAG, "Language identification labeling failed", e)
        promise.reject(
          LanguageIdErrorCodes.IDENTIFY_FAILED,
          "Language identification labeling failed: ${e.message}",
          e
        )
      }
    }
  }

  fun destroyLanguageId(
    instanceId: String,
    promise: Promise
  ) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(LanguageIdErrorCodes.DESTROY_FAILED, "Failed to release resources", e)
    }
  }

  companion object {
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeCompute(
      instanceId: String,
      samples: FloatArray,
      sampleRate: Int,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeComputeFromBuffer(
      instanceId: String,
      bufferId: String,
      startSample: Int,
      endSampleExclusive: Int,
    ): HashMap<String, Any>?

    /** One lease for all spans: one compute map per span, a failed span ends the list. */
    @JvmStatic
    private external fun nativeComputeSpansFromBuffer(
      instanceId: String,
      bufferId: String,
      starts: IntArray,
      ends: IntArray,
    ): List<HashMap<String, Any>>?

    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
