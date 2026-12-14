package com.sherpaonnx.errors

import com.sherpaonnx.SherpaOnnxNativeLoader

/** JNI crossing of the shared provider reader (`sherpaonnx::ProviderFailureProvider`). */
internal object ProviderFailureNative {
  init {
    SherpaOnnxNativeLoader.ensureLoaded()
  }

  /** The provider a `<MODULE>_PROVIDER_FAILED` text names, `unknown` when it names none. */
  @JvmStatic external fun nativeProviderOf(message: String): String
}
