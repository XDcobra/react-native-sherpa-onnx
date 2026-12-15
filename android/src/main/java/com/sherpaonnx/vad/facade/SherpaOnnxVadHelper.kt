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
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.audio.pipeline.OfflineRun
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.audio.pipeline.PipelineNotFoundException
import com.sherpaonnx.audio.pipeline.PipelineNotRunningException
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.sherpaonnx.livePipeline.InstancePipelines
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
import java.util.concurrent.atomic.AtomicBoolean

class SherpaOnnxVadHelper internal constructor(
  moduleInvalidated: AtomicBoolean,
  private val context: ReactApplicationContext,
  private val nativeDetectVadModel: (
    modelDir: String?,
    assetName: String?,
    modelType: String,
    quantization: String?
  ) -> HashMap<String, Any>?
) {
  constructor(
    context: ReactApplicationContext,
    nativeDetectVadModel: (String?, String?, String, String?) -> HashMap<String, Any>?,
  ) : this(AtomicBoolean(false), context, nativeDetectVadModel)

  private val livePipelines = InstancePipelines(moduleInvalidated)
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
     * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
     * `modelPaths` the custom path map. The native side resolves everything first (a failure
     * leaves the old engine untouched), then re-inits the id in the engine registry and runs
     * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine
     * to end. Returns success, or `code` (the VAD code row of the shared C++) and `error`, with
     * the provider fields either way.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** sampleRate and windowSize of the engine of the id (under a lease); throws coded. */
    @JvmStatic
    private external fun nativeInstanceInfo(instanceId: String): HashMap<String, Any>?

    // Every call below holds a native lease on the engine for its duration and throws a coded
    // VAD_INVALID_ARGUMENT / VAD_INSTANCE_NOT_FOUND when the id has no usable engine.
    @JvmStatic
    private external fun nativeAcceptWaveform(instanceId: String, samples: FloatArray)

    /** The whole offline run under one lease: { chunks, sampleRate, segments }. */
    @JvmStatic
    private external fun nativeRunOffline(instanceId: String, bufferId: String): HashMap<String, Any>?

    @JvmStatic
    private external fun nativeFlush(instanceId: String)

    @JvmStatic
    private external fun nativeReset(instanceId: String)

    @JvmStatic
    private external fun nativeIsSpeechDetected(instanceId: String): Boolean

    @JvmStatic
    private external fun nativePopSegments(instanceId: String): ArrayList<HashMap<String, Any>>?

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()

    private fun segmentsOf(raw: List<*>?): List<VadSegment> {
      if (raw == null) return emptyList()
      val out = ArrayList<VadSegment>(raw.size)
      for (entry in raw) {
        val item = entry as? Map<*, *> ?: continue
        val start = (item["startSample"] as? Number)?.toLong() ?: 0L
        val end = (item["endSample"] as? Number)?.toLong() ?: start
        val durationUs = (item["durationUs"] as? Number)?.toLong() ?: 0L
        out.add(VadSegment(startSample = start, endSample = end, durationUs = durationUs))
      }
      return out
    }
  }

  /** The engine of an id through native calls; each call leases the engine natively (no state here). */
  private class NativeVadRuntime(private val instanceId: String) : VadRuntime {
    override fun acceptWaveform(chunk: FloatArray) = nativeAcceptWaveform(instanceId, chunk)

    override fun flush() = nativeFlush(instanceId)

    override fun reset() = nativeReset(instanceId)

    override fun isSpeechDetected(): Boolean = nativeIsSpeechDetected(instanceId)

    override fun popSegments(): List<VadSegment> = segmentsOf(nativePopSegments(instanceId))
  }

  /**
   * What the engine of the id runs with, from native code (the registry is the only state of an
   * instance); throws a coded VAD_INVALID_ARGUMENT / VAD_INSTANCE_NOT_FOUND.
   */
  private fun instanceConfig(instanceId: String): VadInstanceConfig {
    val info = nativeInstanceInfo(instanceId)
      ?: throw IllegalStateException("VAD instance info returned null: $instanceId")
    return VadInstanceConfig(
      instanceId = instanceId,
      sampleRate = (info["sampleRate"] as Number).toInt(),
      windowSize = (info["windowSize"] as Number).toInt(),
      runtime = NativeVadRuntime(instanceId),
    )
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
    removedInstanceId = livePipelines.clearPipeline(pipelineId)
    return removedInstanceId
  }

  private fun stopAndRemovePipelineForInstance(instanceId: String): String? {
    // The quiesce step: revokes the starts on their way, then stops the tracked pipeline.
    val pipelineId = livePipelines.pipelineOf(instanceId)
    livePipelines.stopActive(instanceId)
    if (pipelineId == null) return null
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
    // A converter only: the shared C++ checks the id, resolves the options (vad/sherpa-onnx-vad-init.h),
    // re-inits the id in the engine registry and names the code of a failure (the VAD code row).
    val optionMap = typedOptionMap(options)
    val modelPaths = options
      ?.takeIf { it.hasKey("modelPaths") && it.getType("modelPaths") == ReadableType.Map }
      ?.getMap("modelPaths")
      ?.let { typedOptionMap(it) }
    val result = nativeInitialize(instanceId, optionMap, modelPaths, Runnable { stopAndRemovePipelineForInstance(instanceId) })
    if (result == null) {
      promise.reject(VadErrorCodes.INTERNAL_ERROR, "VAD init returned no result")
      return
    }
    if (result["success"] as? Boolean != true) {
      ProviderErrors.rejectInitFailure(
        promise,
        result["code"] as? String ?: VadErrorCodes.INTERNAL_ERROR,
        result["error"] as? String ?: "VAD init failed",
        ProviderErrors.reportOf(result),
      )
      return
    }
    promise.resolve(Arguments.createMap().apply { ProviderErrors.putExecutionProvider(this, result) })
  }

  fun startVadPipeline(instanceId: String, audioInBufferId: String, segmentOutBufferId: String, options: ReadableMap?, promise: Promise) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startVadPipeline(reservation, instanceId, audioInBufferId, segmentOutBufferId, options, promise)
    }
  }

  private fun startVadPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    audioInBufferId: String,
    segmentOutBufferId: String,
    options: ReadableMap?,
    promise: Promise,
  ) {
    val cfg = try {
      instanceConfig(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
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
      val oldPid = livePipelines.pipelineOf(instanceId)
      if (!livePipelines.replaceActive(instanceId)) {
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
      workers[worker.pipelineId] = worker
      val pipelineId =
        try {
          livePipelines.registerAndStart(worker, onStarted = { lease.claimInput(0) }) { completion ->
            livePipelines.clear(instanceId, completion.pipelineId)
            workers.remove(completion.pipelineId)
            StreamingPipelineEvents.emitCompleted(context, completion)
          }
        } catch (e: Throwable) {
          // A worker that did not start leaves no pipeline behind for the instance.
          workers.remove(worker.pipelineId, worker)
          throw e
        }
      if (!reservation.commit(pipelineId)) {
        // A destroy or re-init ran since the start began and may have missed the worker.
        StreamingPipelineRegistry.stop(pipelineId)
        promise.reject(
          VadErrorCodes.INSTANCE_NOT_FOUND,
          "VAD instance was destroyed or re-initialized while the pipeline started: $instanceId",
        )
        return@withLiveStart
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
    // The instance first (blank id, no usable engine), then the one shared preflight.
    try {
      nativeInstanceInfo(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    // One shared preflight (the input: kind, existence, not empty; an offline segment output:
    // kind, existence, still empty), the same on both platforms. A live segment output is
    // appended to and not checked here.
    try {
      OfflineRun.preflight(
        OfflineRun.VAD,
        audioInBufferId,
        segmentOutBufferId = if (segmentOutBufferId.startsWith("seg_live_")) "" else segmentOutBufferId,
      )
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    val offlineOut = if (segmentOutBufferId.startsWith("seg_off_")) SegmentPipelineRegistry.getOffline(segmentOutBufferId) else null
    val liveOut = if (segmentOutBufferId.startsWith("seg_live_")) SegmentPipelineRegistry.getLive(segmentOutBufferId) else null
    if (offlineOut == null && liveOut == null) {
      promise.reject(VadErrorCodes.BUFFER_NOT_FOUND, "Segment output buffer not found: $segmentOutBufferId")
      return
    }
    val records = mutableListOf<SegmentRecord>()
    // The native detector reports an engine failure (ONNX Runtime Run / execution
    // provider error) as a RuntimeException: reject instead of crashing the app.
    val stats = try {
      runAcceptFlushPopSegmentation(
        instanceId = instanceId,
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
    }
    if (offlineOut != null) {
      offlineOut.populate(records)
    }
    val out = Arguments.createMap().apply {
      putDouble("chunksProcessed", stats.chunksProcessed.toDouble())
      putDouble("unitsRead", stats.unitsRead.toDouble())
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
    /** The samples the native run read (the buffer's own count, answered by the acquire). */
    val unitsRead: Int,
  )

  /** iOS-aligned offline path, one native call under one lease: reset → windows → flush → pop. */
  private fun runAcceptFlushPopSegmentation(
    instanceId: String,
    sourceAudioBufferId: String,
    liveOut: com.sherpaonnx.segment.pipeline.LiveSegmentEntry?,
    records: MutableList<SegmentRecord>,
  ): OfflineInferenceStats {
    // The instance and the buffer fail coded (NativeCodedException); only a failed engine run is left.
    val run = nativeRunOffline(instanceId, sourceAudioBufferId)
      ?: throw IllegalStateException("VAD failed to read the offline audio buffer: $sourceAudioBufferId")
    val sampleRate = (run["sampleRate"] as Number).toInt()
    val segments = segmentsOf(run["segments"] as? List<*>)
    var speechDurationUs = 0L
    for (segment in segments) {
      appendSegmentRecord(
        records,
        liveOut,
        sourceAudioBufferId,
        sampleRate,
        segment.startSample.toSegmentSample(),
        segment.endSample.toSegmentSample(),
        1.0,
      )
      speechDurationUs += segment.durationUs
    }
    return OfflineInferenceStats(
      chunksProcessed = (run["chunks"] as Number).toInt(),
      segmentCount = segments.size,
      speechDurationUs = speechDurationUs,
      unitsRead = (run["frameCount"] as Number).toInt(),
    )
  }

  private fun appendSegmentRecord(
    records: MutableList<SegmentRecord>,
    liveTarget: com.sherpaonnx.segment.pipeline.LiveSegmentEntry?,
    sourceAudioBufferId: String,
    sampleRate: Int,
    start: Int,
    end: Int,
    confidence: Double,
  ) {
    val durationUs = SegmentRecord.framesToUs((end - start).toLong(), sampleRate)
    if (liveTarget != null) {
      liveTarget.appendSegment(
        "speech",
        sourceAudioBufferId,
        start,
        end,
        sampleRate,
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
          sampleRate = sampleRate,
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
    val knownByInstance = livePipelines.isTracked(pipelineId)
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
    try {
      // The instance first (the same answer as the iOS bridge for a blank, unknown, destroyed or
      // uninitialized id); a running pipeline answers from its own state, else the engine (leased).
      nativeInstanceInfo(instanceId)
      val pipelineId = livePipelines.pipelineOf(instanceId)
      val worker = if (pipelineId == null) null else workers[pipelineId]
      promise.resolve(worker?.isSpeechDetectedNow() ?: nativeIsSpeechDetected(instanceId))
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    }
  }

  fun destroyVad(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { stopAndRemovePipelineForInstance(instanceId) })
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    promise.resolve(null)
  }

  fun shutdown() {
    // The watcher stops each registered worker after start() returns. A stop here
    // could join the worker on the module thread or race an unfinished start.
    livePipelines.stopAll()
    workers.clear()
    nativeShutdownAll()
  }

  private fun emitVadEvent(instanceId: String, pipelineId: String, type: String, payload: Map<String, Any?>) {
    try {
      val body = Arguments.createMap().apply {
        putString("type", type)
        putString("instanceId", instanceId)
        val effectivePipelineId = pipelineId.ifBlank { livePipelines.pipelineOf(instanceId) ?: "" }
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
