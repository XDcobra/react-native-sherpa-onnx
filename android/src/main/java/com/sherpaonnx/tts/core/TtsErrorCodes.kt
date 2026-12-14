package com.sherpaonnx.tts.core

/**
 * The TTS code the Kotlin side has to recognise (not reject with). The init and instance codes of
 * the native side come from the shared C++ code row (tts/sherpa-onnx-tts-codes.h `kTtsCodes`).
 */
internal object TtsErrorCodes {
  /**
   * The native code of a use of an instance without a usable engine. A live worker that gets it
   * from a native call ends quietly: its engine was destroyed or re-initialized under it, and the
   * pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "TTS_INSTANCE_NOT_FOUND"
}
