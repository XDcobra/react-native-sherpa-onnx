package com.sherpaonnx.slid.facade

import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.sherpaonnx.bridge.JniWritables
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.bridge.computePayload
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.slid.core.LanguageIdDebug
import com.sherpaonnx.slid.core.LanguageIdErrorCodes
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.livePipeline.InstancePipelines
import com.facebook.react.bridge.ReadableType
import java.util.concurrent.atomic.AtomicBoolean

internal class SherpaOnnxLanguageIdHelper(moduleInvalidated: AtomicBoolean) {
  /**
   * The offline live pipeline of each instance (busy policy of its start; stopped by the
   * registry's quiesce step before a re-init or a destroy releases the engine).
   */
  internal val livePipelines = InstancePipelines(moduleInvalidated)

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
    val raw = computePayload(nativeCompute(instanceId, samples, sampleRate))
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
      promise.resolve(JniWritables.soValueMap(result, LanguageIdErrorCodes.INIT_FAILED))
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: OutOfMemoryError) {
      promise.reject(LanguageIdErrorCodes.LANGUAGE_ID_OUT_OF_MEMORY, e.message ?: "Out of memory", e)
    } catch (e: Exception) {
      Log.e(LanguageIdErrorCodes.TAG, "Failed to initialize language identification", e)
      promise.reject(
        LanguageIdErrorCodes.INIT_FAILED,
        "Failed to initialize language identification: ${e.message}",
        e,
      )
    }
  }

  private fun computeLang(
    instanceId: String,
    bufferId: String,
    startSample: Double?,
    endSample: Double?,
    where: String,
  ): Map<String, Any> {
    val opId = LanguageIdDebug.nextOpId()
    LanguageIdDebug.computeEnter(
      slidIdentity = instanceId.hashCode(),
      where = where,
      opId = opId,
      detail = "instanceId=$instanceId bufferId=$bufferId start=$startSample end=$endSample",
    )
    try {
      return computePayload(nativeComputeFromBuffer(
        instanceId,
        bufferId,
        startSample != null,
        startSample ?: 0.0,
        endSample ?: 0.0,
      ))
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
    durationsUs: LongArray,
    where: String,
  ): Map<String, Any> {
    val opId = LanguageIdDebug.nextOpId()
    LanguageIdDebug.computeEnter(
      slidIdentity = instanceId.hashCode(),
      where = where,
      opId = opId,
      detail = "instanceId=$instanceId bufferId=$bufferId spans=${starts.size}",
    )
    try {
      return computePayload(nativeComputeSpansFromBuffer(instanceId, bufferId, starts, ends, durationsUs))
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
        val payload = computeLang(instanceId, audioBufferId, startSample, endSample, "offline.identify")
        promise.resolve(JniWritables.soValueMap(payload, LanguageIdErrorCodes.IDENTIFY_FAILED))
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
        val allSegments = segmentsInEntry.snapshotSegments()
        val speechSpans = allSegments.filter { it.kind == "speech" && it.endSample > it.startSample }

        val payload = computeLangs(
          instanceId,
          audioInId,
          IntArray(speechSpans.size) { speechSpans[it].startSample },
          IntArray(speechSpans.size) { speechSpans[it].endSample },
          LongArray(speechSpans.size) { speechSpans[it].durationUs },
          "offline.label",
        )
        val labels = payload["segments"] as? List<*> ?: error("Missing native language segments")
        check(labels.size == speechSpans.size) { "Incomplete native language segments" }
        val records = speechSpans.mapIndexed { i, span ->
          val row = labels[i] as Map<*, *>
          val lang = row["lang"] as String
          span.copy(
            sourceAudioBufferId = audioInId,
            durationUs = span.durationUs.takeIf { it > 0L } ?: (row["durationUs"] as Number).toLong(),
            payloadJson = """{"source":"languageId","lang":"$lang"}""",
          )
        }
        val result = JniWritables.soValueMap(payload, LanguageIdErrorCodes.IDENTIFY_FAILED)
        segmentsOutEntry.populate(records)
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
        if (ProviderErrors.rejectIfProviderFailure(promise, e)) return@run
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
      hasRange: Boolean,
      startSample: Double,
      endSample: Double,
    ): HashMap<String, Any>?

    /** One lease for all spans. A failed span fails the whole run. */
    @JvmStatic
    private external fun nativeComputeSpansFromBuffer(
      instanceId: String,
      bufferId: String,
      starts: IntArray,
      ends: IntArray,
      durationsUs: LongArray,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
