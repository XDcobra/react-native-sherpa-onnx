package com.sherpaonnx.vad.facade

import com.sherpaonnx.detect.DetectPaths
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.errors.ProviderErrors
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReadableType
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.PipelineNotFoundException
import com.sherpaonnx.audio.pipeline.PipelineNotRunningException
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.lifecycle.ActivePipelineStop
import com.sherpaonnx.lifecycle.NativeInstanceGate
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.claimInput
import com.sherpaonnx.livePipeline.liveAudioInput
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.segment.pipeline.SegmentRecord
import com.sherpaonnx.segment.pipeline.SegmentPipelineRegistry
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.vad.core.VadErrorCodes
import com.sherpaonnx.vad.core.VadInstanceConfig
import com.sherpaonnx.vad.core.toSegmentSample
import com.sherpaonnx.vad.core.VadRuntime
import com.sherpaonnx.vad.core.VadSegment
import com.sherpaonnx.vad.pipeline.VadPipelineWorker
import java.util.concurrent.ConcurrentHashMap

class SherpaOnnxVadHelper(
  private val context: ReactApplicationContext,
  private val nativeDetectVadModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?
) {
  private val instances = ConcurrentHashMap<String, VadInstanceConfig>()
  private val instancePipeline = ConcurrentHashMap<String, String>()
  private val workers = ConcurrentHashMap<String, VadPipelineWorker>()

  companion object {
    private const val TAG = "SherpaOnnx:vad"

    /** Live audio in (cursor, the model's rate) and live segment out, both recording. */
    private val VAD_START =
      LiveStartSpec(
        StartCodesId.Vad,
        LiveBufferSpec(LiveBufKind.LIVE_AUDIO, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true, pin = true),
        LiveBufferSpec(LiveBufKind.LIVE_SEG, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )

    /**
     * The whole init in one native call: `options` is the caller's option map as typed values
     * (initMode, modelDir, modelType, quantization and the scalars; no defaults here), `modelPaths`
     * the custom path map. Releases the old engine of the id first. Returns success / error and,
     * on success, the modelType, sampleRate and windowSize the engine runs with.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
    ): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeAcceptWaveform(instanceId: String, samples: FloatArray)

    @JvmStatic
    private external fun nativeAcceptOfflineBuffer(
      instanceId: String,
      bufferId: String,
      windowSize: Int,
    ): Int

    @JvmStatic
    private external fun nativeFlush(instanceId: String)

    @JvmStatic
    private external fun nativeReset(instanceId: String)

    @JvmStatic
    private external fun nativeIsSpeechDetected(instanceId: String): Boolean

    @JvmStatic
    private external fun nativePopSegments(instanceId: String): ArrayList<HashMap<String, Any>>?

    @JvmStatic
    private external fun nativeHasInstance(instanceId: String): Boolean

    @JvmStatic
    private external fun nativeUnload(instanceId: String)

    @JvmStatic
    private external fun nativeShutdownAll()
  }

  private class NativeVadRuntime(
    private val instanceId: String,
    private val unloadOnClose: Boolean = false,
  ) : VadRuntime {
    @Volatile private var closed = false

    @Synchronized
    override fun acceptWaveform(chunk: FloatArray) {
      if (closed) return
      nativeAcceptWaveform(instanceId, chunk)
    }

    @Synchronized
    override fun flush() {
      if (closed) return
      nativeFlush(instanceId)
    }

    @Synchronized
    override fun reset() {
      if (closed) return
      nativeReset(instanceId)
    }

    @Synchronized
    override fun isSpeechDetected(): Boolean {
      if (closed) return false
      return nativeIsSpeechDetected(instanceId)
    }

    @Synchronized
    override fun popSegments(): List<VadSegment> {
      if (closed) return emptyList()
      val raw = nativePopSegments(instanceId) ?: return emptyList()
      val out = ArrayList<VadSegment>(raw.size)
      for (item in raw) {
        val start = (item["startSample"] as? Number)?.toLong() ?: 0L
        val end = (item["endSample"] as? Number)?.toLong() ?: start
        val durationUs = (item["durationUs"] as? Number)?.toLong() ?: 0L
        out.add(VadSegment(startSample = start, endSample = end, durationUs = durationUs))
      }
      return out
    }

    @Synchronized
    override fun close() {
      if (closed) return
      closed = true
      if (unloadOnClose) {
        try {
          nativeUnload(instanceId)
        } catch (_: Exception) {
        }
      }
    }
  }

  private fun releaseRuntimeSafely(cfg: VadInstanceConfig, where: String) {
    val gateKey = cfg.gateKey()
    val inFlight = NativeInstanceGate.inFlight(gateKey)
    if (inFlight > 0) {
      Log.w(TAG, "UNLOAD_DURING_COMPUTE where=$where instanceId=${cfg.instanceId} inFlight=$inFlight")
    }
    NativeInstanceGate.releaseWhenIdle(gateKey) {
      try {
        nativeUnload(cfg.instanceId)
      } catch (_: Exception) {
      }
      try {
        cfg.runtime.close()
      } catch (_: Exception) {
      }
    }
  }

  private fun stopAndRemovePipelineInternal(pipelineId: String): String? {
    // Through the registry first: it records the stop before the worker ends, so the pipeline
    // completes with reason `stopped`.
    try {
      StreamingPipelineRegistry.stop(pipelineId)
    } catch (_: Exception) {
    }
    val worker = workers[pipelineId]
    try {
      worker?.stop()
    } catch (_: Exception) {
    }
    try {
      StreamingPipelineRegistry.remove(pipelineId)
    } catch (_: Exception) {
    }
    workers.remove(pipelineId)
    var removedInstanceId: String? = null
    instancePipeline.entries.removeIf { entry ->
      val match = entry.value == pipelineId
      if (match) {
        removedInstanceId = entry.key
      }
      match
    }
    return removedInstanceId
  }

  private fun stopAndRemovePipelineForInstance(instanceId: String): String? {
    val pipelineId = ActivePipelineStop.stopForInstance(
      instanceId = instanceId,
      activeByInstance = instancePipeline,
      removeFromRegistry = true,
    ) ?: return null
    try {
      workers[pipelineId]?.stop()
    } catch (_: Exception) {
    }
    workers.remove(pipelineId)
    return pipelineId
  }

  fun detectVadModel(
    modelDir: String,
    assetName: String?,
    modelType: String?,
    quantization: String?,
    promise: Promise
  ) {
    try {
      val result = nativeDetectVadModel(modelDir, assetName, modelType ?: "auto", quantization)
      if (result == null) {
        promise.reject(VadErrorCodes.INTERNAL_ERROR, "VAD model detection returned null")
        return
      }
      val map = Arguments.createMap()
      map.putBoolean("success", result["success"] as? Boolean ?: false)
      val error = result["error"] as? String
      if (!error.isNullOrBlank()) map.putString("error", error)
      val mt = result["modelType"] as? String
      if (!mt.isNullOrBlank()) map.putString("modelType", mt)
      map.putBoolean("isStreaming", result["isStreaming"] as? Boolean ?: false)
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
        map.putArray("languages", arr)
      }
      val quantizationOut = result["quantization"] as? String
      if (!quantizationOut.isNullOrBlank()) map.putString("quantization", quantizationOut)
      val detectionSources = result["detectionSources"] as? ArrayList<*>
      if (!detectionSources.isNullOrEmpty()) {
        val arr = Arguments.createArray()
        for (entry in detectionSources) {
          val value = entry as? String
          if (!value.isNullOrBlank()) arr.pushString(value)
        }
        map.putArray("detectionSources", arr)
      }
      DetectPaths.putInto(map, result)
      promise.resolve(map)
    } catch (e: Exception) {
      promise.reject(VadErrorCodes.INTERNAL_ERROR, "VAD model detection failed: ${e.message}", e)
    }
  }

  fun initializeVad(instanceId: String, options: ReadableMap?, promise: Promise) {
    if (instanceId.isBlank()) {
      promise.reject(VadErrorCodes.INVALID_ARGUMENT, "instanceId is required")
      return
    }
    try {
      // A converter only: the shared C++ owns the init mode rules, the model detection, the
      // defaults and every range check (vad/sherpa-onnx-vad-init.h).
      val optionMap = typedOptionMap(options)
      val modelPaths = options
        ?.takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
        ?.getMap("modelPaths")
        ?.let { typedOptionMap(it) }

      // Re-init: the live pipeline of the instance stops and its engine is released before the
      // new one loads (native side); a failed init leaves the id uninitialized.
      val previous = instances.remove(instanceId)
      stopAndRemovePipelineForInstance(instanceId)
      var raw: HashMap<String, Any>? = null
      if (previous != null) {
        val ran = NativeInstanceGate.releaseWhenIdle(previous.gateKey()) {
          raw = nativeInitialize(instanceId, optionMap, modelPaths)
        }
        try {
          previous.runtime.close()
        } catch (_: Exception) {
        }
        if (!ran) {
          promise.reject(VadErrorCodes.INIT_FAILED, "VAD instance is still in use: $instanceId")
          return
        }
      } else {
        raw = nativeInitialize(instanceId, optionMap, modelPaths)
      }
      val result = raw
      val ok = result?.get("success") as? Boolean ?: false
      if (!ok) {
        val err = result?.get("error") as? String ?: "Failed to initialize VAD runtime"
        if (NativeFailures.isOutOfMemory(result)) {
          ProviderErrors.rejectOutOfMemory(promise, result, VadErrorCodes.OUT_OF_MEMORY, "Not enough memory to initialize VAD ($err)")
          return
        }
        ProviderErrors.rejectInit(promise, result, VadErrorCodes.INIT_FAILED, err)
        return
      }
      val modelType = result?.get("modelType") as? String
      val sampleRate = (result?.get("sampleRate") as? Number)?.toInt()
      val windowSize = (result?.get("windowSize") as? Number)?.toInt()
      if (modelType == null || sampleRate == null || windowSize == null) {
        promise.reject(VadErrorCodes.INIT_FAILED, "VAD init returned no engine settings")
        return
      }
      instances[instanceId] = VadInstanceConfig(
        instanceId = instanceId,
        modelType = modelType,
        sampleRate = sampleRate,
        windowSize = windowSize,
        runtime = NativeVadRuntime(instanceId),
      )
      promise.resolve(Arguments.createMap().apply { ProviderErrors.putExecutionProvider(this, result) })
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(VadErrorCodes.OUT_OF_MEMORY, "Not enough memory to initialize VAD (${e.message})", e)
    } catch (e: Exception) {
      promise.reject(VadErrorCodes.INIT_FAILED, "Failed to initialize VAD runtime: ${e.message}", e)
    }
  }

  fun startVadPipeline(instanceId: String, audioInBufferId: String, segmentOutBufferId: String, options: ReadableMap?, promise: Promise) {
    val cfg = instances[instanceId]
    if (cfg == null || !nativeHasInstance(instanceId)) {
      promise.reject(VadErrorCodes.INVALID_ARGUMENT, "VAD instance not initialized: $instanceId")
      return
    }
    if (!audioInBufferId.startsWith("live_")) {
      promise.reject(VadErrorCodes.BUFFER_KIND_MISMATCH, "audioInBufferId must be a live audio buffer")
      return
    }
    if (!segmentOutBufferId.startsWith("seg_live_")) {
      promise.reject(VadErrorCodes.BUFFER_KIND_MISMATCH, "segmentOutBufferId must be a live segment buffer")
      return
    }
    // The input runs at the model's rate.
    promise.withLiveStart(
      VAD_START,
      arrayOf(audioInBufferId, segmentOutBufferId),
      intArrayOf(cfg.sampleRate, 0),
    ) { lease ->
      val chunkSize = options?.takeIf { it.hasKey("chunkSize") && !it.isNull("chunkSize") }?.getDouble("chunkSize")?.toInt()
        ?: 512
      // Busy, after the buffers: the shared replace path (stop -> wait until the registry dropped
      // it, which records its end as `stopped`). An old pipeline that still runs after the wait
      // keeps the engine: the new start is refused instead of running next to it.
      val oldPid = instancePipeline[instanceId]
      if (!ActivePipelineStop.stopForReplace(instanceId, instancePipeline)) {
        promise.reject(
          VadErrorCodes.PIPELINE_ALREADY_RUNNING,
          "VAD pipeline already running for instance: $instanceId (the previous one did not stop in time)",
        )
        return@withLiveStart
      }
      if (oldPid != null) workers.remove(oldPid)
      var workerRef: VadPipelineWorker? = null
      val worker = VadPipelineWorker(
        instanceId = instanceId,
        inputEntry = PipelineAudioRegistry.liveHandle(audioInBufferId, lease.sampleRate(0)),
        input = lease.liveAudioInput(0, audioInBufferId),
        outputEntry = SegmentPipelineRegistry.liveHandle(segmentOutBufferId),
        config = cfg,
        chunkSize = chunkSize,
        emitEvent = { type, payload -> emitVadEvent(instanceId, workerRef?.pipelineId ?: "", type, payload) }
      )
      workerRef = worker
      // Tracked before it starts: a pipeline that ends (or is stopped) right away finds its entries
      // and its completion removes them.
      instancePipeline[instanceId] = worker.pipelineId
      workers[worker.pipelineId] = worker
      val pipelineId =
        try {
          StreamingPipelineRegistry.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
            instancePipeline.remove(instanceId, completion.pipelineId)
            workers.remove(completion.pipelineId)
            StreamingPipelineEvents.emitCompleted(context, completion)
          }
        } catch (e: Throwable) {
          // A worker that did not start leaves no pipeline behind for the instance.
          instancePipeline.remove(instanceId, worker.pipelineId)
          workers.remove(worker.pipelineId, worker)
          throw e
        }
      val map = Arguments.createMap()
      map.putString("pipelineId", pipelineId)
      promise.resolve(map)
    }
  }

  fun runVadOffline(
    instanceId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    @Suppress("UNUSED_PARAMETER") options: ReadableMap?,
    promise: Promise,
  ) {
    val cfg = instances[instanceId]
    if (cfg == null || !nativeHasInstance(instanceId)) {
      promise.reject(VadErrorCodes.INVALID_ARGUMENT, "VAD instance not initialized: $instanceId")
      return
    }
    // One shared preflight (kind, existence, not empty), the same on both platforms.
    try {
      OfflineRun.preflight(OfflineRun.VAD, audioInBufferId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val audio = PipelineAudioRegistry.getOffline(audioInBufferId)
    if (audio == null) {
      // Released between the preflight and here.
      promise.reject(VadErrorCodes.BUFFER_NOT_FOUND, "Offline audio buffer not found: $audioInBufferId")
      return
    }
    val offlineOut = if (segmentOutBufferId.startsWith("seg_off_")) SegmentPipelineRegistry.getOffline(segmentOutBufferId) else null
    val liveOut = if (segmentOutBufferId.startsWith("seg_live_")) SegmentPipelineRegistry.getLive(segmentOutBufferId) else null
    if (offlineOut == null && liveOut == null) {
      promise.reject(VadErrorCodes.BUFFER_NOT_FOUND, "Segment output buffer not found: $segmentOutBufferId")
      return
    }
    val records = mutableListOf<SegmentRecord>()
    val gateKey = cfg.gateKey()
    if (!NativeInstanceGate.beginUse(gateKey)) {
      promise.reject(VadErrorCodes.INVALID_ARGUMENT, "VAD instance released: $instanceId")
      return
    }
    // The native detector reports an engine failure (ONNX Runtime Run / execution
    // provider error) as a RuntimeException: reject instead of crashing the app.
    val stats = try {
      runAcceptFlushPopSegmentation(
        cfg = cfg,
        sourceAudioBufferId = audioInBufferId,
        liveOut = liveOut,
        records = records,
      )
    } catch (e: NativeCodedException) {
      // A gone instance, or the input buffer itself (missing, file changed in place, bad range).
      rejectCoded(promise, e)
      return
    } catch (e: NativeOutOfMemoryException) {
      Log.e("SherpaOnnxVad", "runVadOffline", e)
      promise.reject(VadErrorCodes.OUT_OF_MEMORY, offlineOomMessage(e.message), e)
      return
    } catch (e: OutOfMemoryError) {
      Log.e("SherpaOnnxVad", "runVadOffline", e)
      promise.reject(VadErrorCodes.OUT_OF_MEMORY, offlineOomMessage(e.message), e)
      return
    } catch (e: Exception) {
      Log.e("SherpaOnnxVad", "runVadOffline", e)
      promise.reject(VadErrorCodes.INTERNAL_ERROR, "VAD failed: ${e.message}", e)
      return
    } finally {
      NativeInstanceGate.endUse(gateKey)
    }
    if (offlineOut != null) {
      offlineOut.populate(records)
    }
    val out = Arguments.createMap().apply {
      putDouble("chunksProcessed", stats.chunksProcessed.toDouble())
      putDouble("unitsRead", audio.numSamples.toDouble())
      putDouble("unitsWritten", stats.segmentCount.toDouble())
      putDouble("segmentCount", stats.segmentCount.toDouble())
      putDouble("speechDurationUs", stats.speechDurationUs.toDouble())
    }
    promise.resolve(out)
  }

  private fun offlineOomMessage(detail: String?): String {
    val base = "Not enough memory for offline voice activity detection. Use a streaming VAD pipeline for large inputs."
    return if (detail.isNullOrBlank()) base else "$base ($detail)"
  }

  private data class OfflineInferenceStats(
    val chunksProcessed: Int,
    val segmentCount: Int,
    val speechDurationUs: Long,
  )

  /** iOS-aligned offline path: windowed AcceptWaveform → Flush → PopSegments. */
  private fun runAcceptFlushPopSegmentation(
    cfg: VadInstanceConfig,
    sourceAudioBufferId: String,
    liveOut: com.sherpaonnx.segment.pipeline.LiveSegmentEntry?,
    records: MutableList<SegmentRecord>,
  ): OfflineInferenceStats {
    val frameSize = cfg.windowSize.coerceAtLeast(1)
    cfg.runtime.reset()
    val chunksProcessed = nativeAcceptOfflineBuffer(cfg.instanceId, sourceAudioBufferId, frameSize)
    if (chunksProcessed < 0) {
      // The instance and the buffer fail coded (NativeCodedException); only a failed engine run is left.
      throw IllegalStateException("VAD failed to read the offline audio buffer: $sourceAudioBufferId")
    }
    cfg.runtime.flush()
    val segments = cfg.runtime.popSegments()
    var speechDurationUs = 0L
    for (segment in segments) {
      appendSegmentRecord(
        records,
        liveOut,
        sourceAudioBufferId,
        cfg,
        segment.startSample.toSegmentSample(),
        segment.endSample.toSegmentSample(),
        1.0,
      )
      speechDurationUs += segment.durationUs
    }
    return OfflineInferenceStats(
      chunksProcessed = chunksProcessed,
      segmentCount = segments.size,
      speechDurationUs = speechDurationUs,
    )
  }

  private fun appendSegmentRecord(
    records: MutableList<SegmentRecord>,
    liveTarget: com.sherpaonnx.segment.pipeline.LiveSegmentEntry?,
    sourceAudioBufferId: String,
    cfg: VadInstanceConfig,
    start: Int,
    end: Int,
    confidence: Double,
  ) {
    val durationUs = SegmentRecord.framesToUs((end - start).toLong(), cfg.sampleRate)
    if (liveTarget != null) {
      liveTarget.appendSegment(
        "speech",
        sourceAudioBufferId,
        start,
        end,
        cfg.sampleRate,
        durationUs,
        confidence,
        """{"source":"vad","engine":"vad","decision":"model","score":$confidence}"""
      )
    } else {
      records.add(
        SegmentRecord(
          id = "seg_off_${start}_${end}",
          kind = "speech",
          sourceAudioBufferId = sourceAudioBufferId,
          startSample = start,
          endSample = end,
          sampleRate = cfg.sampleRate,
          durationUs = durationUs,
          confidence = confidence,
          payloadJson = """{"source":"vad","engine":"vad","decision":"model","score":$confidence}"""
        )
      )
    }
  }

  fun flushVad(pipelineId: String, promise: Promise) = StreamingPipelineRegistry.flush(pipelineId).whenComplete { _, err ->
    if (err != null) rejectControl(promise, err) else promise.resolve(null)
  }
  fun resetVad(pipelineId: String, promise: Promise) = StreamingPipelineRegistry.reset(pipelineId).whenComplete { _, err ->
    if (err != null) rejectControl(promise, err) else promise.resolve(null)
  }

  /** Unknown id: VAD_PIPELINE_NOT_FOUND. Finished pipeline: its stored error code, else PIPELINE_NOT_RUNNING (flush never gets that far, the registry resolves it). */
  private fun rejectControl(promise: Promise, err: Throwable) {
    val code = when (err) {
      is PipelineNotFoundException -> VadErrorCodes.PIPELINE_NOT_FOUND
      is PipelineNotRunningException -> err.code
      else -> VadErrorCodes.INTERNAL_ERROR
    }
    // A failed pipeline keeps its provider (a provider failure) or the buffer it named in userInfo.
    val info = (err as? PipelineNotRunningException)?.userInfo
    if (info != null) promise.reject(code, err.message, err, info) else promise.reject(code, err.message, err)
  }
  fun stopVadPipeline(pipelineId: String, promise: Promise) {
    val knownByWorker = workers.containsKey(pipelineId)
    val knownByInstance = instancePipeline.containsValue(pipelineId)
    val knownByRegistry = StreamingPipelineRegistry.getStatus(pipelineId) != null
    if (!knownByWorker && !knownByInstance && !knownByRegistry) {
      promise.reject(VadErrorCodes.PIPELINE_NOT_FOUND, "VAD pipeline not found: $pipelineId")
      return
    }
    stopAndRemovePipelineInternal(pipelineId)
    promise.resolve(null)
  }

  fun getVadPipelineStatus(pipelineId: String, promise: Promise) {
    val status = StreamingPipelineRegistry.getStatus(pipelineId)
    if (status == null) {
      promise.reject(VadErrorCodes.PIPELINE_NOT_FOUND, "VAD pipeline not found: $pipelineId")
      return
    }
    val map = Arguments.createMap().apply {
      StreamingPipelineEvents.putStatusFields(this, pipelineId, status)
      putBoolean("isFlushing", false)
      putInt("queueDepth", workers[pipelineId]?.queueDepthNow() ?: 0)
    }
    promise.resolve(map)
  }

  fun isVadSpeechDetected(instanceId: String, promise: Promise) {
    val pipelineId = instancePipeline[instanceId]
    val worker = if (pipelineId == null) null else workers[pipelineId]
    if (worker != null) {
      promise.resolve(worker.isSpeechDetectedNow())
      return
    }
    if (nativeHasInstance(instanceId)) {
      promise.resolve(nativeIsSpeechDetected(instanceId))
      return
    }
    // Unknown or uninitialized (a failed re-init): the same answer as the iOS bridge.
    promise.reject(VadErrorCodes.INVALID_ARGUMENT, "VAD instance not initialized: $instanceId")
  }

  fun destroyVad(instanceId: String, promise: Promise) {
    stopAndRemovePipelineForInstance(instanceId)
    val instance = instances.remove(instanceId)
    if (instance != null) {
      releaseRuntimeSafely(instance, where = "unload:$instanceId")
    } else {
      nativeUnload(instanceId)
    }
    promise.resolve(null)
  }

  fun shutdown() {
    val pipelineIds = mutableSetOf<String>()
    pipelineIds.addAll(instancePipeline.values)
    pipelineIds.addAll(workers.keys)
    pipelineIds.forEach { stopAndRemovePipelineInternal(it) }
    for ((id, cfg) in instances) {
      releaseRuntimeSafely(cfg, where = "shutdown:$id")
    }
    instances.clear()
    instancePipeline.clear()
    workers.clear()
    nativeShutdownAll()
  }

  private fun emitVadEvent(instanceId: String, pipelineId: String, type: String, payload: Map<String, Any?>) {
    try {
      val body = Arguments.createMap().apply {
        putString("type", type)
        putString("instanceId", instanceId)
        val effectivePipelineId = pipelineId.ifBlank { instancePipeline[instanceId] ?: "" }
        putString("pipelineId", effectivePipelineId)
        putDouble("ts", System.currentTimeMillis().toDouble())
        payload.forEach { (k, v) ->
          when (v) {
            null -> putNull(k)
            is String -> putString(k, v)
            is Boolean -> putBoolean(k, v)
            is Int -> putInt(k, v)
            is Long -> putDouble(k, v.toDouble())
            is Float -> putDouble(k, v.toDouble())
            is Double -> putDouble(k, v)
            else -> putString(k, v.toString())
          }
        }
      }
      context.getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java).emit("vadEvent", body)
    } catch (_: Exception) {
    }
  }
}
