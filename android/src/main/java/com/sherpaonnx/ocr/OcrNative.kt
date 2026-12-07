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

  @JvmStatic
  external fun nativeLoad(
    instanceId: String,
    modelDir: String,
    modelType: String,
    numThreads: Int,
    provider: String?,
    maxSideLen: Int,
    useOrientationCls: Boolean,
    detBoxThresh: Float = -1f,
    detBoxScoreThresh: Float = -1f,
    detUnclipRatio: Float = 1.5f,
    maxNewTokens: Int = 0,
    maxPixels: Int = 0,
    quantization: String? = null,
    /** Absolute path overrides keyed like ValidateOcrPaths (`det`, `rec`, …). */
    pathOverrides: HashMap<String, String>? = null,
  )

  @JvmStatic external fun nativeUnload(instanceId: String)

  /** The attempt report (JSON) of the instance's last [nativeLoad], success or failure; "" when none ran. */
  @JvmStatic external fun nativeProviderReport(instanceId: String): String

  @JvmStatic
  external fun nativeGetCapabilities(instanceId: String): HashMap<String, Any>?

  @JvmStatic
  external fun nativeRecognize(
    instanceId: String,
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

  @JvmStatic external fun nativeCancelRecognize(operationId: String)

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
