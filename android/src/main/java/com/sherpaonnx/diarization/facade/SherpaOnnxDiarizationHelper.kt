package com.sherpaonnx.diarization.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.diarization.core.DiarizationErrorCodes
import com.sherpaonnx.diarization.core.DiarizationProgressCallback
import com.sherpaonnx.diarization.pipeline.DiarizationStreamingPipelineWorker
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.segment.pipeline.SegmentPipelineException
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart

internal class SherpaOnnxDiarizationHelper(
  @Suppress("UnusedPrivateProperty")
  private val context: ReactApplicationContext,
  private val nativeDetectDiarizationModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?,
  ) -> HashMap<String, Any>?,
) {
  /**
   * The live pipeline of each streaming instance (busy policy of its start: a new start stops the
   * running pipeline of the instance after its buffer check; stopped by the registry's quiesce step
   * before a re-init or a destroy releases the engine).
   */
  private val livePipelines = InstancePipelines()

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  fun detectDiarizationModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise,
  ) {
    try {
      val result =
        nativeDetectDiarizationModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_DETECT_FAILED,
          "Diarization model detection returned null",
        )
        return
      }
      promise.resolve(detectResultToWritable(result))
    } catch (e: Exception) {
      Log.e(DiarizationErrorCodes.TAG, "Diarization detection failed", e)
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_DETECT_FAILED,
        "Diarization model detection failed: ${e.message}",
        e,
      )
    }
  }

  /**
   * A converter only: the shared C++ checks the id, resolves the options
   * (diarization/sherpa-onnx-diarization-offline-init.h: rows, the two model paths), re-inits the
   * id in the engine registry and names the code of a failure (the diarization code row). The
   * quantization of the models is applied by the TS layer when it resolves a model source.
   */
  fun initializeDiarization(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    val optionMap = typedOptionMap(options)
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitializeDiarization(instanceId, optionMap, Runnable {}) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(DiarizationErrorCodes.DIARIZATION_INIT_FAILED, "Diarization initialization returned null")
        return
      }
      if (result["success"] as? Boolean != true) {
        val message =
          (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Failed to initialize diarization"
        Log.e(DiarizationErrorCodes.TAG, "initializeDiarization failed: instanceId=$instanceId error=$message")
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: DiarizationErrorCodes.DIARIZATION_INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      Log.i(
        DiarizationErrorCodes.TAG,
        "initializeDiarization ok: instanceId=$instanceId sampleRate=${result["sampleRate"]}",
      )
      promise.resolve(initResultToWritable(result))
    } catch (e: Exception) {
      Log.e(DiarizationErrorCodes.TAG, "Failed to initialize diarization", e)
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_INIT_FAILED,
        "Failed to initialize diarization: ${e.message}",
        e,
      )
    }
  }

  fun diarizeOffline(
    instanceId: String,
    audioInBufferId: String,
    segmentsOutBufferId: String,
    includeOverlap: Boolean,
    operationId: String?,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    if (audioInBufferId.isBlank()) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND,
        "audioInBufferId is required",
      )
      return
    }
    if (segmentsOutBufferId.isBlank()) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND,
        "segmentsOutBufferId is required",
      )
      return
    }

    run {
      try {
        // One shared preflight (the input: kind, existence, not empty), the same on both platforms.
        OfflineRun.preflight(OfflineRun.DIARIZATION, audioInBufferId)
        val audioInEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
        if (audioInEntry == null) {
          // Released between the preflight and here.
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND,
            "Offline audio buffer not found: $audioInBufferId",
          )
          return@run
        }
        if (!segmentsOutBufferId.startsWith("seg_off_")) {
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_BUFFER_KIND_MISMATCH,
            "Expected an offline segment buffer (seg_off_*) for segmentsOut, got: $segmentsOutBufferId",
          )
          return@run
        }

        val offlineOut = SegmentPipelineRegistry.getOffline(segmentsOutBufferId)
        if (offlineOut == null) {
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND,
            "Offline segment buffer not found: $segmentsOutBufferId",
          )
          return@run
        }
        // The segment output is still empty (shared preflight, SEGMENT_INVALID_STATE otherwise).
        OfflineRun.preflight(OfflineRun.DIARIZATION, "", segmentOutBufferId = segmentsOutBufferId)

        Log.i(
          DiarizationErrorCodes.TAG,
          "diarizeOffline: instanceId=$instanceId audioIn=$audioInBufferId " +
            "segmentsOut=$segmentsOutBufferId " +
            "numSamples=${audioInEntry.numSamples} sampleRate=${audioInEntry.sampleRate}",
        )
        val result = nativeProcessDiarizationFromBuffer(
          instanceId,
          audioInBufferId,
          includeOverlap,
          operationId?.let { makeOfflineProgressCallback(instanceId, it) },
        )
        if (result == null) {
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_FAILED,
            "Diarization process returned null",
          )
          return@run
        }
        val success = result["success"] as? Boolean ?: false
        if (!success) {
          val error = result["error"] as? String
          val errorCode = (result["errorCode"] as? String)?.takeIf { it.isNotBlank() }
            ?: DiarizationErrorCodes.DIARIZATION_FAILED
          val code =
            if (errorCode == DiarizationErrorCodes.DIARIZATION_CANCELLED ||
              error?.contains("cancel", ignoreCase = true) == true
            ) {
              DiarizationErrorCodes.DIARIZATION_CANCELLED
            } else {
              errorCode
            }
          ProviderErrors.reject(
            promise,
            code,
            error?.takeIf { it.isNotBlank() } ?: "Diarization process failed",
          )
          return@run
        }

        val sampleRate =
          (result["sampleRate"] as? Number)?.toInt()?.takeIf { it > 0 }
            ?: audioInEntry.sampleRate
        @Suppress("UNCHECKED_CAST")
        val segments =
          result["segments"] as? ArrayList<HashMap<String, Any>> ?: arrayListOf()
        val records = ArrayList<SegmentRecord>(segments.size)
        for (seg in segments) {
          val startSec = (seg["start"] as? Number)?.toDouble() ?: 0.0
          val endSec = (seg["end"] as? Number)?.toDouble() ?: 0.0
          val speaker = (seg["speaker"] as? Number)?.toInt() ?: 0
          val confidence = (seg["confidence"] as? Number)?.toDouble()
          val startSample =
            kotlin.math
              .round(startSec * sampleRate)
              .toInt()
              .coerceAtLeast(0)
          val endSample =
            kotlin.math
              .round(endSec * sampleRate)
              .toInt()
              .coerceAtLeast(startSample)
          val durationUs = SegmentRecord.framesToUs((endSample - startSample).toLong(), sampleRate)
          records.add(
            SegmentRecord(
              id = "seg_off_${startSample}_${endSample}",
              kind = "diarization",
              sourceAudioBufferId = audioInBufferId,
              startSample = startSample,
              endSample = endSample,
              sampleRate = sampleRate,
              durationUs = durationUs,
              confidence = confidence,
              payloadJson = """{"source":"diarization","speaker":$speaker}""",
            ),
          )
        }
        try {
          offlineOut.populate(records)
        } catch (e: SegmentPipelineException) {
          promise.reject(
            e.code,
            e.message ?: "Failed to populate offline segment buffer",
            e,
          )
          return@run
        }

        promise.resolve(processResultToWritableWritten(result, records.size, sampleRate))
      } catch (e: NativeCodedException) {
        // The input buffer itself failed (missing, file changed in place, bad range).
        rejectCoded(promise, e)
      } catch (e: Exception) {
        Log.e(DiarizationErrorCodes.TAG, "diarizeOffline failed", e)
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Failed to diarize audio: ${e.message}",
          e,
        )
      }
    }
  }

  fun reclusterDiarization(
    instanceId: String,
    numClusters: Double,
    threshold: Double,
    computeConfidence: Boolean,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    run {
      try {
        val result = nativeReclusterDiarization(
          instanceId,
          numClusters.toInt(),
          threshold.toFloat(),
          computeConfidence,
        )
        if (result == null) {
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_FAILED,
            "Diarization recluster returned null",
          )
          return@run
        }
        val success = result["success"] as? Boolean ?: false
        if (!success) {
          val error = result["error"] as? String
          val errorCode = (result["errorCode"] as? String)?.takeIf { it.isNotBlank() }
            ?: DiarizationErrorCodes.DIARIZATION_FAILED
          ProviderErrors.reject(
            promise,
            errorCode,
            error?.takeIf { it.isNotBlank() } ?: "Diarization recluster failed",
          )
          return@run
        }
        promise.resolve(processResultToWritable(result))
      } catch (e: NativeCodedException) {
        rejectCoded(promise, e)
      } catch (e: Exception) {
        Log.e(DiarizationErrorCodes.TAG, "reclusterDiarization failed", e)
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Failed to recluster: ${e.message}",
          e,
        )
      }
    }
  }

  fun getDiarizationClusterEmbeddings(instanceId: String, promise: Promise) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    run {
      try {
        val list = nativeGetClusterEmbeddings(instanceId)
        if (list == null) {
          promise.reject(DiarizationErrorCodes.DIARIZATION_FAILED, "Cluster embeddings returned null")
          return@run
        }
        val arr = Arguments.createArray()
        for (entry in list) {
          val map = Arguments.createMap()
          val speaker = entry["speaker"] as? Int ?: 0
          map.putInt("speaker", speaker)
          val embedding = entry["embedding"] as? FloatArray
          val embArr = Arguments.createArray()
          if (embedding != null) {
            for (v in embedding) {
              embArr.pushDouble(v.toDouble())
            }
          }
          map.putArray("embedding", embArr)
          arr.pushMap(map)
        }
        promise.resolve(arr)
      } catch (e: NativeCodedException) {
        rejectCoded(promise, e)
      } catch (e: Exception) {
        Log.e(DiarizationErrorCodes.TAG, "getDiarizationClusterEmbeddings failed", e)
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Failed to get cluster embeddings: ${e.message}",
          e,
        )
      }
    }
  }

  fun cancelDiarization(instanceId: String, promise: Promise) {
    if (instanceId.isBlank()) {
      promise.resolve(null)
      return
    }
    try {
      // Synchronous so AbortSignal can interrupt an in-flight process on the executor.
      nativeCancelDiarization(instanceId)
      promise.resolve(null)
    } catch (e: Exception) {
      Log.e(DiarizationErrorCodes.TAG, "cancelDiarization failed", e)
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_FAILED,
        "Failed to cancel diarization: ${e.message}",
        e,
      )
    }
  }

  fun destroyDiarization(instanceId: String, promise: Promise) {
    try {
      // Cancels a run in flight, then the deferred-free destroy: native drops the id at once (no new
      // use) and releases the engine when its last running use ends. Never waits, never busy.
      nativeCancelDiarization(instanceId)
      nativeUnloadDiarization(instanceId, Runnable {})
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      Log.e(DiarizationErrorCodes.TAG, "destroyDiarization failed", e)
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_DESTROY_FAILED,
        "Failed to unload diarization: ${e.message}",
        e,
      )
    }
  }

  private fun initResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    ProviderErrors.putExecutionProvider(map, result)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val errorCode = result["errorCode"] as? String
    if (!errorCode.isNullOrBlank()) map.putString("errorCode", errorCode)
    val sampleRate = result["sampleRate"] as? Int
    if (sampleRate != null && sampleRate > 0) {
      map.putInt("sampleRate", sampleRate)
    }
    return map
  }

  private fun processResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val errorCode = result["errorCode"] as? String
    if (!errorCode.isNullOrBlank()) map.putString("errorCode", errorCode)

    val segmentsArr = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val segments = result["segments"] as? ArrayList<HashMap<String, Any>> ?: arrayListOf()
    for (seg in segments) {
      val m = Arguments.createMap()
      val start = (seg["start"] as? Number)?.toDouble() ?: 0.0
      val end = (seg["end"] as? Number)?.toDouble() ?: 0.0
      val speaker = (seg["speaker"] as? Number)?.toInt() ?: 0
      m.putDouble("start", start)
      m.putDouble("end", end)
      m.putInt("speaker", speaker)
      val confidence = (seg["confidence"] as? Number)?.toDouble()
      if (confidence != null) {
        m.putDouble("confidence", confidence)
      }
      segmentsArr.pushMap(m)
    }
    map.putArray("segments", segmentsArr)

    val numSpeakers = (result["numSpeakers"] as? Number)?.toInt() ?: 0
    map.putInt("numSpeakers", numSpeakers)
    val sampleRate = (result["sampleRate"] as? Number)?.toInt() ?: 0
    map.putInt("sampleRate", sampleRate)

    @Suppress("UNCHECKED_CAST")
    val spf = result["speakersPerFrame"] as? ArrayList<*>
    if (!spf.isNullOrEmpty()) {
      val spfArr = Arguments.createArray()
      for (entry in spf) {
        val v = (entry as? Number)?.toInt() ?: continue
        spfArr.pushInt(v)
      }
      if (spfArr.size() > 0) {
        map.putArray("speakersPerFrame", spfArr)
      }
    }
    return map
  }

  /** Product diarize path: segments already written to segmentsOut; omit timeline array. */
  private fun processResultToWritableWritten(
    result: HashMap<String, Any>,
    segmentCount: Int,
    sampleRate: Int,
  ): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val errorCode = result["errorCode"] as? String
    if (!errorCode.isNullOrBlank()) map.putString("errorCode", errorCode)
    map.putArray("segments", Arguments.createArray())
    map.putInt("segmentCount", segmentCount)
    val numSpeakers = (result["numSpeakers"] as? Number)?.toInt() ?: 0
    map.putInt("numSpeakers", numSpeakers)
    map.putInt("sampleRate", sampleRate)

    @Suppress("UNCHECKED_CAST")
    val spf = result["speakersPerFrame"] as? ArrayList<*>
    if (!spf.isNullOrEmpty()) {
      val spfArr = Arguments.createArray()
      for (entry in spf) {
        val v = (entry as? Number)?.toInt() ?: continue
        spfArr.pushInt(v)
      }
      if (spfArr.size() > 0) {
        map.putArray("speakersPerFrame", spfArr)
      }
    }
    return map
  }

  private fun detectResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    map.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val mt = result["modelType"] as? String
    if (!mt.isNullOrBlank()) map.putString("modelType", mt)

    val models = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val detected = result["detectedModels"] as? ArrayList<HashMap<String, String>> ?: arrayListOf()
    for (entry in detected) {
      val m = Arguments.createMap()
      m.putString("type", entry["type"] ?: "")
      m.putString("modelDir", entry["modelDir"] ?: "")
      models.pushMap(m)
    }
    map.putArray("detectedModels", models)

    val languages = result["languages"] as? ArrayList<*>
    if (!languages.isNullOrEmpty()) {
      val arr = Arguments.createArray()
      for (entry in languages) {
        val value = entry as? String
        if (!value.isNullOrBlank()) arr.pushString(value)
      }
      if (arr.size() > 0) map.putArray("languages", arr)
    }

    val quantization = result["quantization"] as? String
    if (!quantization.isNullOrBlank()) map.putString("quantization", quantization)

    val detectionSources = result["detectionSources"] as? ArrayList<*>
    if (!detectionSources.isNullOrEmpty()) {
      val arr = Arguments.createArray()
      for (entry in detectionSources) {
        val value = entry as? String
        if (!value.isNullOrBlank()) arr.pushString(value)
      }
      if (arr.size() > 0) map.putArray("detectionSources", arr)
    }

    DetectPaths.putInto(map, result)

    return map
  }

  /**
   * A converter only (see [initializeDiarization]); the streaming engine's rows live in
   * diarization/sherpa-onnx-diarization-streaming-init.h. The registry's quiesce step stops the
   * live pipeline before a re-init releases the engine.
   */
  fun initializeStreamingDiarization(
    instanceId: String,
    options: ReadableMap,
    promise: Promise,
  ) {
    val optionMap = typedOptionMap(options)
    try {
      @Suppress("UNCHECKED_CAST")
      val result = nativeInitializeStreamingDiarization(
        instanceId,
        optionMap,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (result == null) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_INIT_FAILED,
          "Streaming diarization initialization returned null",
        )
        return
      }
      if (result["success"] as? Boolean != true) {
        val message =
          (result["error"] as? String)?.takeIf { it.isNotBlank() } ?: "Failed to initialize streaming diarization"
        ProviderErrors.rejectInitFailure(
          promise,
          result["code"] as? String ?: DiarizationErrorCodes.DIARIZATION_INIT_FAILED,
          message,
          ProviderErrors.reportOf(result),
        )
        return
      }
      val map = Arguments.createMap()
      map.putBoolean("success", true)
      ProviderErrors.putExecutionProvider(map, result)
      (result["sampleRate"] as? Number)?.toInt()?.let { map.putInt("sampleRate", it) }
      (result["maxSpeakers"] as? Number)?.toInt()?.let { map.putInt("maxSpeakers", it) }
      (result["feedSamples"] as? Number)?.toInt()?.let { map.putInt("feedSamples", it) }
      (result["strideSamples"] as? Number)?.toInt()?.let { map.putInt("strideSamples", it) }
      (result["latencySeconds"] as? Number)?.toDouble()?.let { map.putDouble("latencySeconds", it) }
      promise.resolve(map)
    } catch (e: Exception) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_INIT_FAILED,
        "Failed to initialize streaming diarization: ${e.message}",
        e,
      )
    }
  }

  fun startStreamingDiarizationPipeline(
    instanceId: String,
    audioInBufferId: String,
    segmentsOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startStreamingDiarizationPipeline(
        reservation, instanceId, audioInBufferId, segmentsOutBufferId, options, promise,
      )
    }
  }

  private fun startStreamingDiarizationPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInBufferId: String,
    segmentsOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), under a lease; it also reads the
    // model's rate the input has to run at.
    val modelRate = try {
      @Suppress("UNCHECKED_CAST")
      ((nativeStreamingInstanceInfo(instanceId) as? HashMap<String, Any>)?.get("sampleRate") as? Number)?.toInt() ?: 0
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    // An id of another kind is DIARIZATION_BUFFER_KIND_MISMATCH (an existing buffer of another
    // kind gets the same code from the shared check below), an empty one
    // DIARIZATION_BUFFER_NOT_FOUND.
    if (audioInBufferId.isBlank()) {
      promise.reject(DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND, "audioInBufferId is required")
      return
    }
    if (!audioInBufferId.startsWith("live_")) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_BUFFER_KIND_MISMATCH,
        "Expected live audio buffer (live_*) for audioIn, got: $audioInBufferId",
      )
      return
    }
    if (segmentsOutBufferId.isBlank()) {
      promise.reject(DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND, "segmentsOutBufferId is required")
      return
    }
    if (!segmentsOutBufferId.startsWith("seg_live_")) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_BUFFER_KIND_MISMATCH,
        "Expected live segment buffer (seg_live_*) for segmentsOut, got: $segmentsOutBufferId",
      )
      return
    }

    // The input runs at the model's rate (0 when the engine reports none: any rate).
    promise.withLiveStart(
      DIARIZATION_START,
      arrayOf(audioInBufferId, segmentsOutBufferId),
      intArrayOf(modelRate, 0),
    ) { lease ->
      val chunkSize = options?.takeIf { it.hasKey("chunkSize") && !it.isNull("chunkSize") }
        ?.getDouble("chunkSize")?.toInt() ?: 4096

      try {
        if (!livePipelines.replaceActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "DIARIZATION_PIPELINE_ALREADY_RUNNING",
            "Diarization pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        var workerRef: DiarizationStreamingPipelineWorker? = null
        val worker = DiarizationStreamingPipelineWorker(
          instanceId = instanceId,
          inputEntry = PipelineAudioRegistry.liveHandle(audioInBufferId, lease.sampleRate(0)),
          input = lease.liveAudioInput(0, audioInBufferId),
          outputEntry = SegmentPipelineRegistry.liveHandle(segmentsOutBufferId),
          chunkSize = chunkSize,
          feedNative = { chunk -> nativeFeedStreamingDiarization(instanceId, chunk) },
          flushNative = { nativeFlushStreamingDiarization(instanceId) },
          resetNative = { nativeResetStreamingDiarization(instanceId) },
          emitEvent = { type, payload ->
            emitStreamingEvent(instanceId, workerRef?.pipelineId ?: "", type, payload)
          },
        )
        workerRef = worker

        val pipelineId = StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            DiarizationErrorCodes.DIARIZATION_INSTANCE_NOT_FOUND,
            "Streaming diarization instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }
        val map = Arguments.createMap()
        map.putString("pipelineId", pipelineId)
        promise.resolve(map)
      } catch (e: NativeCodedException) {
        // The engine went away while the worker started (its first native call is coded).
        rejectCoded(promise, e)
      } catch (e: Exception) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Failed to start streaming diarization pipeline: ${e.message}",
          e,
        )
      }
    }
  }

  fun feedStreamingDiarization(
    instanceId: String,
    audioInBufferId: String,
    promise: Promise,
  ) {
    // The instance first (blank id, no usable engine: coded), then the arguments.
    try {
      nativeStreamingInstanceInfo(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val inEntry = PipelineAudioRegistry.getOffline(audioInBufferId)
    if (inEntry == null) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_BUFFER_NOT_FOUND,
        "Audio buffer not found: $audioInBufferId",
      )
      return
    }

    run {
      try {
        val result = nativeFeedStreamingDiarizationFromBuffer(instanceId, audioInBufferId)
        if (result == null) {
          promise.reject(DiarizationErrorCodes.DIARIZATION_FAILED, "Feed returned null")
          return@run
        }
        promise.resolve(processFeedResultToWritable(result))
      } catch (e: NativeCodedException) {
        // The engine is gone, or the input buffer itself failed (missing, file changed in place, bad range).
        rejectCoded(promise, e)
      } catch (e: Exception) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Feed failed: ${e.message}",
          e,
        )
      }
    }
  }

  fun flushStreamingDiarization(instanceId: String, promise: Promise) {
    run {
      try {
        val result = nativeFlushStreamingDiarization(instanceId)
        if (result == null) {
          promise.reject(DiarizationErrorCodes.DIARIZATION_FAILED, "Flush returned null")
          return@run
        }
        promise.resolve(processFeedResultToWritable(result))
      } catch (e: NativeCodedException) {
        rejectCoded(promise, e)
      } catch (e: Exception) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Flush failed: ${e.message}",
          e,
        )
      }
    }
  }

  fun resetStreamingDiarization(instanceId: String, promise: Promise) {
    run {
      try {
        nativeResetStreamingDiarization(instanceId)
        promise.resolve(null)
      } catch (e: NativeCodedException) {
        rejectCoded(promise, e)
      } catch (e: Exception) {
        promise.reject(
          DiarizationErrorCodes.DIARIZATION_FAILED,
          "Reset failed: ${e.message}",
          e,
        )
      }
    }
  }

  fun destroyStreamingDiarization(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnloadStreamingDiarization(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(
        DiarizationErrorCodes.DIARIZATION_DESTROY_FAILED,
        "Release failed: ${e.message}",
        e,
      )
    }
  }

  /** Forwards offline diarize progress as `diarizationProgress` events. */
  private fun makeOfflineProgressCallback(
    instanceId: String,
    operationId: String,
  ): DiarizationProgressCallback =
    DiarizationProgressCallback { fraction, phase, current, total ->
      try {
        if (!context.hasActiveReactInstance()) return@DiarizationProgressCallback
        val payload = Arguments.createMap().apply {
          putString("operationId", operationId)
          putString("instanceId", instanceId)
          putDouble("fraction", fraction.toDouble().coerceIn(0.0, 1.0))
          putString("phase", phase)
          putInt("current", current)
          putInt("total", total)
        }
        context
          .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
          .emit("diarizationProgress", payload)
      } catch (_: Exception) {
        // JS bridge might already be shutting down.
      }
    }

  private fun emitStreamingEvent(
    instanceId: String,
    pipelineId: String,
    type: String,
    payload: Map<String, Any?>,
  ) {
    if (!context.hasActiveReactInstance()) return
    val map = Arguments.createMap()
    map.putString("instanceId", instanceId)
    map.putString("pipelineId", pipelineId)
    map.putString("type", type)
    val dataMap = Arguments.createMap()
    payload.forEach { (k, v) ->
      when (v) {
        is Number -> dataMap.putDouble(k, v.toDouble())
        is String -> dataMap.putString(k, v)
        is Boolean -> dataMap.putBoolean(k, v)
      }
    }
    map.putMap("data", dataMap)
    context
      .getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
      .emit("SherpaOnnxDiarizationEvent", map)
  }

  private fun processFeedResultToWritable(result: HashMap<String, Any>): WritableMap {
    val map = Arguments.createMap()
    map.putBoolean("success", result["success"] as? Boolean ?: false)
    val error = result["error"] as? String
    if (!error.isNullOrBlank()) map.putString("error", error)
    val errorCode = result["errorCode"] as? String
    if (!errorCode.isNullOrBlank()) map.putString("errorCode", errorCode)

    val segmentsArr = Arguments.createArray()
    @Suppress("UNCHECKED_CAST")
    val segments = result["segments"] as? ArrayList<HashMap<String, Any>> ?: arrayListOf()
    for (seg in segments) {
      val m = Arguments.createMap()
      val start = (seg["start"] as? Number)?.toDouble() ?: 0.0
      val end = (seg["end"] as? Number)?.toDouble() ?: 0.0
      val speaker = (seg["speaker"] as? Number)?.toInt() ?: 0
      m.putDouble("start", start)
      m.putDouble("end", end)
      m.putInt("speaker", speaker)
      segmentsArr.pushMap(m)
    }
    map.putArray("segments", segmentsArr)
    return map
  }

  private companion object {
    /** Live audio in (cursor, the model's rate) and live segment out, both recording. */
    private val DIARIZATION_START =
      LiveStartSpec(
        StartCodesId.Diarization,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )

    @JvmStatic
    private external fun nativeInitializeStreamingDiarization(
      instanceId: String,
      options: HashMap<String, Any>,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeStreamingInstanceInfo(instanceId: String): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeFeedStreamingDiarization(
      instanceId: String,
      samples: FloatArray?,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeFeedStreamingDiarizationFromBuffer(
      instanceId: String,
      bufferId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeFlushStreamingDiarization(
      instanceId: String,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeResetStreamingDiarization(
      instanceId: String,
    )

    @JvmStatic
    private external fun nativeUnloadStreamingDiarization(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeInitializeDiarization(
      instanceId: String,
      options: HashMap<String, Any>,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** Throws the coded failure (blank id, no usable engine) when the instance has no engine. */
    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeProcessDiarizationFromBuffer(
      instanceId: String,
      bufferId: String,
      includeOverlap: Boolean,
      progressCallback: DiarizationProgressCallback?,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeReclusterDiarization(
      instanceId: String,
      numClusters: Int,
      threshold: Float,
      computeConfidence: Boolean,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeGetClusterEmbeddings(
      instanceId: String,
    ): ArrayList<HashMap<String, Any>>?

    @JvmStatic
    private external fun nativeCancelDiarization(instanceId: String)

    @JvmStatic
    private external fun nativeUnloadDiarization(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }
}
