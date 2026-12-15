package com.sherpaonnx.tts.core

/**
 * The TTS code the Kotlin side has to recognise (not reject with). The init and instance codes of
 * the native side come from the shared C++ code row (tts/sherpa-onnx-tts-codes.h `kTtsCodes`).
 */
internal object TtsErrorCodes {
  /** The init (or param update) failed in the Kotlin bridge before or around the native call. */
  const val INIT_FAILED = "TTS_INIT_FAILED"
  const val OUT_OF_MEMORY = "TTS_OUT_OF_MEMORY"
  const val GENERATE_FAILED = "TTS_GENERATE_FAILED"

  /** A native generate result without audio (not an error: the segment stays silent). */
  const val EMPTY_OUTPUT = "TTS_EMPTY_OUTPUT"

  /** A plain-text segment without a lexicon fails the same way for every segment (fatal). */
  const val LEXICON_MISSING = "TTS_LEXICON_MISSING"

  /**
   * The native code of a use of an instance without a usable engine. A live worker that gets it
   * from a native call ends quietly: its engine was destroyed or re-initialized under it, and the
   * pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "TTS_INSTANCE_NOT_FOUND"
}
