package com.sherpaonnx.ocr

/**
 * JNI facade for C++ OcrEngine / Detect / Cancel.
 * Loaded via [com.sherpaonnx.SherpaOnnxNativeLoader].
 */
internal object OcrNative {
  /** Progress listeners by operationId: concurrent recognizes on different instances each keep their own. */
  private val progressListeners =
    java.util.concurrent.ConcurrentHashMap<
      String,
      (operationId: String, done: Int, total: Int, phase: String, frameIndex: Int, frameCount: Int) -> Unit,
    >()

  fun registerProgressListener(
    operationId: String,
    listener: (operationId: String, done: Int, total: Int, phase: String, frameIndex: Int, frameCount: Int) -> Unit,
  ) {
    progressListeners[operationId] = listener
  }

  fun unregisterProgressListener(operationId: String) {
    progressListeners.remove(operationId)
  }

  /**
   * The whole init in one call: the shared C++ resolves the options (envelope, rows, family, detect
   * or validate), re-inits the id in the engine registry (`quiesce` stops the recognize runs of
   * the instance first) and answers success with the model facts, or `code` and `error`, with the
   * provider fields either way.
   */
  @JvmStatic
  external fun nativeInitialize(
    instanceId: String,
    options: HashMap<String, Any>,
    modelPaths: HashMap<String, Any>?,
    quiesce: Runnable,
  ): HashMap<String, Any>?

  /** Stops the recognize runs of the instance (the quiesce step of a destroy or re-init). */
  @JvmStatic external fun nativeStopRuns(instanceId: String)

  /**
   * Destroy, deferred-free: the id is gone at once, `quiesce` stops its runs and the engine is
   * released when its last use ends. Never waits, never busy.
   */
  @JvmStatic external fun nativeUnload(instanceId: String, quiesce: Runnable)

  @JvmStatic external fun nativeShutdownAll()

  /**
   * Starts a recognize on the module thread: the run registration, the engine lease and the cancel
   * registration of `operationId` (an earlier cancel of the id is dropped). Throws a coded
   * `OCR_INVALID_ARGUMENT` / `OCR_INSTANCE_NOT_FOUND` without a usable engine. The handle goes to
   * [nativeRecognize], or to [nativeEndRecognize] when the run never starts.
   */
  @JvmStatic external fun nativeBeginRecognize(instanceId: String, operationId: String): Long

  @JvmStatic external fun nativeEndRecognize(handle: Long)

  /** Runs the recognize of [handle] (consumed by this call: lease, run and cancel end with it). */
  @JvmStatic
  external fun nativeRecognize(
    handle: Long,
    imageBufferId: String,
    frameIndices: IntArray?,
    granularity: String?,
    operationId: String?,
    progressMinIntervalMs: Int,
    recognizeSpec: String?,
    readingDirection: String?,
    /** Filled natively (text, spans, OCR layout) when the recognize succeeds. */
    textOutBufferId: String,
  ): HashMap<String, Any>?

  @JvmStatic
  external fun nativeDetect(
    modelDir: String,
    modelType: String?,
    quantization: String?,
  ): HashMap<String, Any>?

  /** Called from JNI during recognize (per backend phase). */
  @JvmStatic
  fun onNativeProgress(
    operationId: String?,
    done: Int,
    total: Int,
    phase: String?,
    frameIndex: Int,
    frameCount: Int,
  ) {
    val op = operationId ?: return
    progressListeners[op]?.invoke(
      op,
      done,
      total,
      phase ?: "recognize",
      frameIndex,
      frameCount,
    )
  }
}
