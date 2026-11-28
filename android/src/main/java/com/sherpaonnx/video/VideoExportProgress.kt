package com.sherpaonnx.video

/**
 * Progress sink for [VideoBufferNative.nativeExportVideo]. JNI looks up
 * `onProgress(int, long, String)` by name, so the class and method are kept
 * in `proguard-rules.pro`.
 */
class VideoExportProgress(private val sink: (percent: Int, encodedUs: Long, phase: String) -> Unit) {
  fun onProgress(percent: Int, encodedUs: Long, phase: String) {
    sink(percent, encodedUs, phase)
  }
}
