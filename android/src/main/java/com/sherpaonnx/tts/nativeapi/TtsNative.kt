package com.sherpaonnx.tts.nativeapi

import com.sherpaonnx.errors.NativeCodedException

/**
 * JNI bridge to shared CXX [sherpaonnx::TtsWrapper].
 * Used by RN TTS services and System TTS.
 */
internal object TtsNative {
  const val SYSTEM_INSTANCE_ID = "__system_tts__"

  /**
   * The whole init in one native call: `options` is the caller's option map as typed values
   * (initMode, modelDir, modelType, quantization and the option rows; no defaults here),
   * `modelPaths` the custom path map. The native side resolves everything first (a failure
   * leaves the old engine untouched), then re-inits the id in the engine registry and runs
   * `quiesce` (stop the live pipeline of the id) before it waits for the uses of the old engine
   * to end. Returns success with sampleRate, numSpeakers, acceptsText and detectedModels, or
   * `code` (the TTS code row of the shared C++) and `error`, with the provider fields either way.
   */
  @JvmStatic
  external fun nativeInitialize(
    instanceId: String,
    options: HashMap<String, Any>,
    modelPaths: HashMap<String, Any>?,
    quiesce: Runnable,
  ): HashMap<String, Any>?

  /**
   * updateTtsParams: `overrides` holds noiseScale / noiseScaleW / lengthScale as numbers (a key
   * that is absent clears the option, NaN keeps the value the engine runs with). Same result as
   * [nativeInitialize], but with no quiesce: an update never stops a live pipeline (the caller
   * refuses it while one runs on the id) and waits the bounded drain for a running synthesis,
   * then answers `TTS_INSTANCE_BUSY`.
   */
  @JvmStatic
  external fun nativeUpdateParams(
    instanceId: String,
    overrides: HashMap<String, Any>,
    /** True while a live pipeline runs on the id: the update is then refused at once as busy (after the instance check). */
    pipelineRunning: Boolean,
  ): HashMap<String, Any>?

  /** sampleRate, numSpeakers, acceptsText and modelType of the engine of the id (under a lease); throws coded. */
  @JvmStatic
  external fun nativeInstanceInfo(instanceId: String): HashMap<String, Any>?

  /**
   * The generation options of a call resolved and checked against the model type of the engine
   * (the same shared parser as [nativeGenerate]) without running one; throws the coded failure.
   * [live]: the live pipeline rules instead of the batch ones.
   */
  @JvmStatic
  external fun nativeCheckGeneration(
    instanceId: String,
    options: HashMap<String, Any>,
    extra: HashMap<String, Any>?,
    live: Boolean,
  )

  /**
   * Holds the reference audio buffer of a live pipeline for its whole run (checked in the order of
   * every offline run: kind, existence, not empty; throws the coded failure). Returns the hold id
   * for [nativeGenerate]; end it with [nativeReleaseReference].
   */
  @JvmStatic
  external fun nativeHoldReference(bufferId: String): Long

  /** Ends a hold of [nativeHoldReference] (an unknown or already released id is a no-op). */
  @JvmStatic
  external fun nativeReleaseReference(holdId: Long)

  /**
   * One generate call under one native lease for the whole run. The text is [text] or, when
   * [textBufferId] is set, the offline text buffer. [options] (sid, speed, silenceScale,
   * numSteps, lang, referenceAudioBufferId, referenceText) and [extra] are parsed by the shared
   * C++ (`sherpa-onnx-tts-generation-options.h`); a [progressCallback] switches to the streaming
   * run (progress, cancel). Throws the coded failure of an invalid option, the model type policy,
   * the instance or a buffer; a model that gave no audio is `success=false` with errorCode / error.
   */
  @JvmStatic
  external fun nativeGenerate(
    instanceId: String,
    text: String?,
    textBufferId: String?,
    options: HashMap<String, Any>,
    extra: HashMap<String, Any>?,
    phonemeCodepoints: Array<IntArray>?,
    tokens: Array<Array<String>>?,
    live: Boolean,
    progressCallback: TtsGenerateProgressCallback?,
    /** A hold of [nativeHoldReference] (a live pipeline keeps its reference audio for the run); 0 acquires the buffer of the options for this call. */
    referenceHold: Long,
  ): HashMap<String, Any>?

  /**
   * Stops the batch generations of the instance that run with an operationId (the quiesce step of a
   * re-init or a destroy); they end as TTS_CANCELLED. A generation without one finishes on its lease.
   */
  @JvmStatic
  external fun nativeStopRuns(instanceId: String)

  /** Destroy (an unknown id is a no-op); runs `quiesce` once no new use can start; throws coded. */
  @JvmStatic
  external fun nativeUnload(instanceId: String, quiesce: Runnable)

  @JvmStatic
  external fun nativeShutdownAll()

  /** The sample rate of the engine of the id; 0 when it has none (System TTS probes). */
  fun sampleRateOf(instanceId: String): Int =
    try {
      (nativeInstanceInfo(instanceId)?.get("sampleRate") as? Number)?.toInt() ?: 0
    } catch (_: NativeCodedException) {
      0
    }

  /** True when the id has a usable engine. */
  fun hasEngine(instanceId: String): Boolean = sampleRateOf(instanceId) > 0

  fun readAudioResult(raw: HashMap<String, Any>?): Pair<FloatArray, Int>? {
    if (raw == null) return null
    if (raw["success"] != true) return null
    val samples = raw["samples"] as? FloatArray ?: return null
    val rate = (raw["sampleRate"] as? Number)?.toInt() ?: 0
    if (samples.isEmpty() || rate <= 0) return null
    // Keep the flag on silent results so the live worker can distinguish them from failures.
    raw.remove("success")
    return samples to rate
  }

  /**
   * Code and message for a generate result without audio. The code comes from the
   * shared C++ wrapper (e.g. `TTS_OUT_OF_MEMORY`, `TTS_EMPTY_OUTPUT`); `TTS_GENERATE_FAILED`
   * when native gave none.
   */
  fun generateError(raw: HashMap<String, Any>?): Pair<String, String> {
    if (raw == null) return "TTS_GENERATE_FAILED" to "native generate returned null"
    val code = (raw["errorCode"] as? String)?.takeIf { it.isNotBlank() } ?: "TTS_GENERATE_FAILED"
    val message = (raw["error"] as? String)?.takeIf { it.isNotBlank() } ?: "TTS generated empty audio"
    return code to message
  }
}
