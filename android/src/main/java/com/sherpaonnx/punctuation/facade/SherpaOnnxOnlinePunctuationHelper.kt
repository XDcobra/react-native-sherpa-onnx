package com.sherpaonnx.punctuation.facade

import com.sherpaonnx.errors.ProviderErrors
import android.os.SystemClock
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.ReactApplicationContext
import com.sherpaonnx.audio.pipeline.StreamingPipelineCompletion
import com.sherpaonnx.audio.pipeline.StreamingPipelineRegistry
import com.facebook.react.bridge.ReadableType
import com.sherpaonnx.bridge.typedOptionMap
import com.sherpaonnx.errors.NativeCodedException
import com.sherpaonnx.errors.NativeFailures
import com.sherpaonnx.errors.NativeOutOfMemoryException
import com.sherpaonnx.livePipeline.StreamingPipelineEvents
import com.sherpaonnx.livePipeline.rejectCoded
import com.sherpaonnx.punctuation.core.PunctuationErrorCodes
import com.sherpaonnx.punctuation.core.PunctuationTextInputNormalization
import com.sherpaonnx.punctuation.pipeline.PunctuationPipelineWorker
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.InstancePipelines
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufNeed
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.text.pipeline.TextPipelineRegistry
import java.util.UUID
import java.util.concurrent.atomic.AtomicBoolean

class SherpaOnnxOnlinePunctuationHelper internal constructor(
  moduleInvalidated: AtomicBoolean,
  private val context: ReactApplicationContext,
) {
  constructor(
    context: ReactApplicationContext,
  ) : this(AtomicBoolean(false), context)

  companion object {
    /** Live text in (segment cursor) and live text out, both recording. */
    private val PUNCTUATION_ONLINE_START =
      LiveStartSpec(
        StartCodesId.Punctuation,
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.IN, LiveBufNeed.RECORDING, openCursor = true),
        LiveBufferSpec(LiveBufKind.LIVE_TEXT, LiveBufRole.OUT, LiveBufNeed.RECORDING),
      )

    /**
     * @param closeFinalSentence the text is the last piece of an input: end it with a full
     *   stop, since the streaming model never marks the last word.
     */
    internal fun addPunctuationOnlineOrThrow(
      instanceId: String,
      text: String,
      closeFinalSentence: Boolean = false,
    ): String {
      @Suppress("UNCHECKED_CAST")
      val raw =
        nativeAddPunctuationOnline(instanceId, text, closeFinalSentence) as? HashMap<String, Any>
        ?: throw IllegalStateException("nativeAddPunctuationOnline returned null")
      val success = raw["success"] as? Boolean ?: false
      if (!success) {
        val err = raw["error"] as? String ?: "Punctuation failed"
        NativeFailures.throwIfOutOfMemory(raw, err)
        ProviderErrors.throwIfProviderFailure(raw)
        throw IllegalStateException(err)
      }
      return raw["text"] as? String ?: ""
    }

    /**
     * The whole init in one native call (see SherpaOnnxPunctuationHelper.nativeInitialize): the
     * native side resolves everything first, re-inits the id in the engine registry and runs
     * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine.
     */
    @JvmStatic
    private external fun nativeInitialize(
      instanceId: String,
      options: HashMap<String, Any>,
      modelPaths: HashMap<String, Any>?,
      quiesce: Runnable,
    ): HashMap<String, Any>?

    /** Throws coded PUNCTUATION_INVALID_ARGUMENT / PUNCTUATION_INSTANCE_NOT_FOUND when the id has no usable engine. */
    @JvmStatic
    private external fun nativeCheckInstance(instanceId: String)

    @JvmStatic
    private external fun nativeAddPunctuationOnline(
      instanceId: String,
      text: String,
      closeFinalSentence: Boolean,
    ): HashMap<String, Any>?

    /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
    @JvmStatic
    private external fun nativeUnload(instanceId: String, quiesce: Runnable)

    @JvmStatic
    private external fun nativeShutdownAll()
  }

  /**
   * Busy policy: a new start stops the running pipeline of the instance (after its buffer check);
   * the registry's quiesce step of a re-init or destroy stops it through the same tracker.
   */
  private val livePipelines = InstancePipelines(moduleInvalidated)

  /** Module shutdown: stops every live pipeline, then releases every idle engine. */
  fun shutdown() {
    livePipelines.stopAll()
    nativeShutdownAll()
  }

  /** A converter only (see SherpaOnnxPunctuationHelper.initializePunctuation). */
  fun initializeStreamingPunctuation(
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
      val raw = nativeInitialize(
        instanceId,
        optionMap,
        modelPaths,
        Runnable { livePipelines.stopActive(instanceId) },
      ) as? HashMap<String, Any>
      if (raw == null) {
        promise.reject(PunctuationErrorCodes.INIT_FAILED, "Punctuation init returned no result")
        return
      }
      if (raw["success"] as? Boolean != true) {
        ProviderErrors.rejectInitFailure(
          promise,
          raw["code"] as? String ?: PunctuationErrorCodes.INIT_FAILED,
          raw["error"] as? String ?: "Failed to initialize online punctuation",
          ProviderErrors.reportOf(raw),
        )
        return
      }
      val out = Arguments.createMap()
      out.putBoolean("success", true)
      out.putString("modelType", raw["modelType"] as? String ?: "")
      ProviderErrors.putExecutionProvider(out, raw)
      val arr = Arguments.createArray()
      for (model in raw["detectedModels"] as? List<*> ?: emptyList<Any>()) {
        val modelMap = model as? Map<*, *> ?: continue
        val w = Arguments.createMap()
        w.putString("type", modelMap["type"] as? String ?: "")
        w.putString("modelDir", modelMap["modelDir"] as? String ?: "")
        arr.pushMap(w)
      }
      out.putArray("detectedModels", arr)
      promise.resolve(out)
    } catch (e: Exception) {
      Log.e("SherpaOnnxPunct", "initializeStreamingPunctuation", e)
      promise.reject(PunctuationErrorCodes.INIT_FAILED, "Failed to initialize online punctuation: ${e.message}", e)
    }
  }

  fun processStreamingPunctuationChunk(
    instanceId: String,
    text: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    try {
      // The instance first (blank id, no usable engine: coded).
      nativeCheckInstance(instanceId)
      val t0 = SystemClock.elapsedRealtime()
      val normalized =
        PunctuationTextInputNormalization.normalize(
          text,
          textInputNormalization,
          PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
        )
      val outText = addPunctuationOnlineOrThrow(instanceId, normalized)
      val t1 = SystemClock.elapsedRealtime()
      val out = Arguments.createMap()
      out.putString("punctuatedText", outText)
      out.putDouble("processingTimeMs", (t1 - t0).toDouble())
      promise.resolve(out)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: NativeOutOfMemoryException) {
      promise.reject(
        PunctuationErrorCodes.OUT_OF_MEMORY,
        "Not enough memory for streaming punctuation (${e.message})",
        e
      )
    } catch (e: Exception) {
      if (ProviderErrors.rejectIfProviderFailure(promise, e)) return
      promise.reject(PunctuationErrorCodes.PUNCTUATE_FAILED, e.message ?: "Punctuation failed", e)
    }
  }

  fun startStreamingPunctuationPipeline(
    instanceId: String,
    inputBufferId: String,
    outputBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    // Reserved before any lease: a destroy or re-init that runs from here on revokes the start, so
    // it can never miss the pipeline (common/SoStartReservations.h).
    livePipelines.reserve(instanceId).use { reservation ->
      startStreamingPunctuationPipeline(reservation, instanceId, inputBufferId, outputBufferId, textInputNormalization, promise)
    }
  }

  private fun startStreamingPunctuationPipeline(
    reservation: InstancePipelines.Reservation,
    instanceId: String,
    inputBufferId: String,
    outputBufferId: String,
    textInputNormalization: String?,
    promise: Promise
  ) {
    try {
      // The instance first: a blank id or an id without a usable engine is a coded failure.
      nativeCheckInstance(instanceId)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
      return
    }
    promise.withLiveStart(PUNCTUATION_ONLINE_START, arrayOf(inputBufferId, outputBufferId)) { lease ->
      try {
        if (!livePipelines.replaceActive(instanceId)) {
          // The old pipeline still runs after the wait: do not run a second one on the same engine.
          promise.reject(
            "PUNCTUATION_PIPELINE_ALREADY_RUNNING",
            "Punctuation pipeline already running for instance: $instanceId (the previous one did not stop in time)",
          )
          return@withLiveStart
        }
        val worker = PunctuationPipelineWorker(
          pipelineId = "punct_pipeline_${UUID.randomUUID()}",
          instanceId = instanceId,
          inputEntry = TextPipelineRegistry.liveHandle(inputBufferId),
          inputCursorId = lease.cursor(0),
          outputEntry = TextPipelineRegistry.liveHandle(outputBufferId),
          textInputNormalization =
            PunctuationTextInputNormalization.resolve(
              textInputNormalization,
              PunctuationTextInputNormalization.DEFAULT_MODE_ONLINE,
            ),
        )
        val pipelineId = livePipelines.registerAndStart(worker, onStarted = { lease.claimCursor(0) }) {
          completion ->
          livePipelines.clear(instanceId, completion.pipelineId)
          StreamingPipelineEvents.emitCompleted(context, completion)
        }
        if (!reservation.commit(pipelineId)) {
          // A destroy or re-init ran since the start began and may have missed the worker.
          StreamingPipelineRegistry.stop(pipelineId)
          promise.reject(
            PunctuationErrorCodes.NOT_FOUND,
            "Punctuation instance was destroyed or re-initialized while the pipeline started: $instanceId",
          )
          return@withLiveStart
        }
        val out = Arguments.createMap()
        out.putString("pipelineId", pipelineId)
        promise.resolve(out)
      } catch (e: Exception) {
        promise.reject(PunctuationErrorCodes.PIPELINE_FAILED, "Failed to start punctuation pipeline: ${e.message}", e)
      }
    }
  }

  fun destroyStreamingPunctuation(instanceId: String, promise: Promise) {
    try {
      // Deferred-free: native drops the id at once (no new use), runs the pipeline stop and
      // releases the engine when its last running use ends. Never waits, never busy.
      nativeUnload(instanceId, Runnable { livePipelines.stopActive(instanceId) })
      promise.resolve(null)
    } catch (e: NativeCodedException) {
      rejectCoded(promise, e)
    } catch (e: Exception) {
      promise.reject(PunctuationErrorCodes.DESTROY_FAILED, "Failed to release streaming punctuation resources", e)
    }
  }
}
