package com.sherpaonnx.separation.core

/**
 * JNI progress bridge for offline separation. Called on the thread that runs the native
 * process call, at most about once per percent and for the last step; `done` of `total` are
 * upstream's chunk counts. Upstream ignores what the call does, so it cannot cancel the pass.
 */
fun interface SeparationProgressCallback {
  fun onProgress(done: Int, total: Int)
}
