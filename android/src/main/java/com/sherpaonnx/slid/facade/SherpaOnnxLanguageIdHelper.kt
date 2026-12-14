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
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.slid.core.LanguageIdDebug
import com.sherpaonnx.slid.core.LanguageIdErrorCodes
import com.sherpaonnx.slid.core.LanguageIdInstance
import java.util.concurrent.ConcurrentHashMap
import com.sherpaonnx.lifecycle.InstanceSerialRunner

internal class SherpaOnnxLanguageIdHelper {
  private val runner = InstanceSerialRunner("sherpa-language-id")
  private val instances = ConcurrentHashMap<String, LanguageIdInstance>()

  fun shutdown() {
    runner.shutdownNow()
    for ((id, inst) in instances) {
      releaseSlidSafely(inst, where = "shutdown:$id")
    }
    instances.clear()
    nativeShutdownAll()
  }

  private fun releaseSlidSafely(inst: LanguageIdInstance, where: String) {
    val gateKey = inst.gateKey()
    val inFlight = NativeInstanceGate.inFlight(gateKey)
    if (inFlight > 0) {
      LanguageIdDebug.warn(
        "UNLOAD_DURING_COMPUTE where=$where instanceId=${inst.instanceId} " +
          "gateKey=$gateKey inFlight=$inFlight",
      )
    }
    val released = NativeInstanceGate.releaseWhenIdle(gateKey) {
      try {
        nativeUnload(inst.instanceId)
      } catch (e: Exception) {
        LanguageIdDebug.warn(
          "unload.releaseError where=$where instanceId=${inst.instanceId} msg=${e.message}",
        )
      }
    }
    LanguageIdDebug.lifecycle(
      "unload.releaseWhenIdle",
      "where=$where instanceId=${inst.instanceId} gateKey=$gateKey " +
        "nativeReleased=$released inFlightWas=$inFlight",
    )
  }

  fun hasInstance(instanceId: String): Boolean =
    instances.containsKey(instanceId) && nativeHasInstance(instanceId)

  fun getInstance(instanceId: String): LanguageIdInstance? = instances[instanceId]

  /**
   * Compute without acquiring [NativeInstanceGate] — caller must already hold the gate
   * (live pipeline worker).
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
      // The native code (LANGUAGE_ID_NOT_INITIALIZED for an instance that is gone) crosses as it is.
      (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() }?.let { throw NativeCodedException(it, err) }
      throw IllegalStateException(err)
    }
    return (raw["lang"] as? String)?.trim().orEmpty()
  }

  fun initializeLanguageId(
    instanceId: String,
    options: ReadableMap,
    promise: Promise
  ) {
    if (instanceId.isBlank()) {
      promise.reject(LanguageIdErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }

    val encoder = if (options.hasKey("encoder")) options.getString("encoder") ?: "" else ""
    val decoder = if (options.hasKey("decoder")) options.getString("decoder") ?: "" else ""

    if (encoder.isBlank()) {
      promise.reject(LanguageIdErrorCodes.INIT_FAILED, "encoder path is required")
      return
    }
    if (decoder.isBlank()) {
      promise.reject(LanguageIdErrorCodes.INIT_FAILED, "decoder path is required")
      return
    }

    val tailPaddings = if (options.hasKey("tailPaddings")) options.getInt("tailPaddings") else -1
    val numThreads = if (options.hasKey("numThreads")) options.getInt("numThreads") else 1
    val provider = if (options.hasKey("provider")) options.getString("provider") ?: "cpu" else "cpu"
    val debug = if (options.hasKey("debug")) options.getBoolean("debug") else false

    runner.run("languageId:$instanceId") {
      try {
        instances.remove(instanceId)?.let { old ->
          releaseSlidSafely(old, where = "reinit:$instanceId")
        }

        @Suppress("UNCHECKED_CAST")
        val raw = nativeInitialize(
          instanceId,
          encoder,
          decoder,
          tailPaddings,
          numThreads,
          provider,
          debug,
        ) as? HashMap<String, Any>
        val success = raw?.get("success") as? Boolean ?: false
        if (!success) {
          val err = raw?.get("error") as? String ?: "Failed to initialize SLID"
          NativeFailures.throwIfOutOfMemory(raw, err)
          ProviderErrors.rejectInit(promise, raw, LanguageIdErrorCodes.INIT_FAILED, err)
          return@run
        }

        instances[instanceId] = LanguageIdInstance(instanceId)
        val result = Arguments.createMap()
        result.putBoolean("success", true)
        ProviderErrors.putExecutionProvider(result, raw)
        promise.resolve(result)
      } catch (e: OutOfMemoryError) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM initializing SLID", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.initMessage("spoken-language-identification"),
          e
        )
      } catch (e: NativeOutOfMemoryException) {
        Log.e(LanguageIdErrorCodes.TAG, "OOM initializing SLID (native): ${e.message}", e)
        promise.reject(
          LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY,
          OfflineOomError.initMessage("spoken-language-identification", e.message),
          e
        )
      } catch (e: Exception) {
        Log.e(LanguageIdErrorCodes.TAG, "Failed to initialize SLID", e)
        promise.reject(
          LanguageIdErrorCodes.INIT_FAILED,
          "Failed to initialize SLID: ${e.message}",
          e
        )
      }
    }
  }

  private fun computeLang(
    instanceId: String,
    bufferId: String,
    startSample: Int,
    endSampleExclusive: Int,
    sampleRate: Int,
    where: String,
  ): String {
    val inst = instances[instanceId]
      ?: throw NativeCodedException(LanguageIdErrorCodes.NOT_INITIALIZED, "SLID instance not found: $instanceId")
    val gateKey = inst.gateKey()
    if (!NativeInstanceGate.beginUse(gateKey)) {
      throw NativeCodedException(LanguageIdErrorCodes.NOT_INITIALIZED, "SLID instance released: $instanceId")
    }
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
        // The native code (LANGUAGE_ID_NOT_INITIALIZED for an instance that is gone) crosses as it is.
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
      NativeInstanceGate.endUse(gateKey)
    }
  }

  fun identifyLanguageOffline(
    instanceId: String,
    audioBufferId: String,
    startSample: Double?,
    endSample: Double?,
    promise: Promise
  ) {
    if (!hasInstance(instanceId)) {
      promise.reject(LanguageIdErrorCodes.NOT_INITIALIZED, "SLID instance not found: $instanceId")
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

    runner.run("languageId:$instanceId") {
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
    if (instanceId.isBlank()) {
      promise.reject(LanguageIdErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }
    if (!hasInstance(instanceId)) {
      promise.reject(LanguageIdErrorCodes.NOT_INITIALIZED, "SLID instance not found: $instanceId")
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

    runner.run("languageId:$instanceId") {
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

        val records = ArrayList<SegmentRecord>(speechSpans.size)
        val segmentsArray = Arguments.createArray()
        val switchesArray = Arguments.createArray()
        val durationByLang = HashMap<String, Double>()
        var totalSpeechDurationUs = 0.0
        var previousLang: String? = null

        for (i in speechSpans.indices) {
          val span = speechSpans[i]
          val start = span.startSample.coerceAtLeast(0)
          val end = span.endSample.coerceAtMost(audioInEntry.numSamples)
          val lang = computeLang(instanceId, audioInId, start, end, sampleRate, "offline.label")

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
    runner.run("languageId:$instanceId") {
      try {
        val inst = instances.remove(instanceId)
        if (inst != null) {
          LanguageIdDebug.lifecycle(
            "unload.begin",
            "instanceId=$instanceId inFlight=${NativeInstanceGate.inFlight(inst.gateKey())}",
          )
          releaseSlidSafely(inst, where = "unload:$instanceId")
          LanguageIdDebug.lifecycle("unload.done", "instanceId=$instanceId")
        } else {
          // Ensure JNI map is cleared even if Kotlin bookkeeping missed it.
          nativeUnload(instanceId)
          LanguageIdDebug.lifecycle("unload.miss", "instanceId=$instanceId")
        }
        promise.resolve(null)
      } catch (e: Exception) {
        Log.w(LanguageIdErrorCodes.TAG, "Error unloading SLID instance: ${e.message}", e)
        promise.resolve(null)
      }
    }
  }

  companion object {
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      encoder: String,
      decoder: String,
      tailPaddings: Int,
      numThreads: Int,
      provider: String,
      debug: Boolean,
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

    @JvmStatic
    private external fun nativeHasInstance(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeUnload(instanceId: String)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
