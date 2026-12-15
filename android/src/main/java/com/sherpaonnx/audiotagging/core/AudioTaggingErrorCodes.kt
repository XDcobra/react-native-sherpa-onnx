package com.sherpaonnx.audiotagging.core

/**
 * The audio tagging codes the Kotlin bridge rejects with itself (buffers, pipelines, run
 * failures). The init and instance codes of the native side (invalid option, init failed, out of
 * memory, provider failed, instance busy, instance not found) come from the shared C++ code row
 * (audio_tagging/sherpa-onnx-audio-tagging-init.h `kAudioTaggingCodes`). Must match iOS and TypeScript.
 */
internal object AudioTaggingErrorCodes {
  const val TAG = "SherpaOnnx:audioTagging"
  const val INIT_FAILED = "AUDIO_TAGGING_INIT_FAILED"
  /**
   * The native code of a use of an instance without a usable engine (the shared C++ code row). A
   * live worker that gets it from a native call ends quietly: its engine was destroyed or
   * re-initialized under it, and the pipeline is being stopped.
   */
  const val INSTANCE_NOT_FOUND = "AUDIO_TAGGING_INSTANCE_NOT_FOUND"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val DESTROY_FAILED = "AUDIO_TAGGING_DESTROY_FAILED"
  const val BUFFER_NOT_FOUND = "AUDIO_TAGGING_BUFFER_NOT_FOUND"
  const val TAG_FAILED = "AUDIO_TAGGING_TAG_FAILED"
  const val INVALID_ARGUMENT = "AUDIO_TAGGING_INVALID_ARGUMENT"
  const val OUT_OF_MEMORY = "AUDIO_TAGGING_OUT_OF_MEMORY"
}
