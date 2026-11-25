package com.sherpaonnx.audiopeaks

/** JNI for the native audio peaks (android/src/main/cpp/jni/video/sherpa-onnx-audiopeaks-jni.cpp). */
internal object AudioPeaksNative {
  init {
    System.loadLibrary("sherpaonnx")
  }

  /** `kind`: 0 AudioBuffer id, 1 file path, 2 video buffer id. Returns JSON; failures carry `errorCode`. */
  external fun nativeCompute(kind: Int, ref: String, numbers: DoubleArray, operationId: String): String

  external fun nativeRenderImage(
    peaksId: String,
    numbers: DoubleArray,
    waveColor: String,
    backgroundColor: String,
  ): String

  external fun nativeCancel(operationId: String)

  external fun nativeRelease(peaksId: String): String

  external fun nativeStats(): String
}
