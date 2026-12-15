package com.sherpaonnx.speakerembedding.core

/**
 * The speaker embedding codes the Kotlin bridge rejects with itself (detect, compute, manager and
 * buffer failures). The init and instance codes of the native side come from the shared C++ code
 * rows (speaker-embedding/sherpa-onnx-speaker-embedding-init.h `kSpeakerEmbeddingCodes`,
 * `kSpeakerEmbeddingManagerCodes`).
 */
internal object SpeakerEmbeddingErrorCodes {
  const val DETECT_FAILED = "SPEAKER_EMBEDDING_DETECT_FAILED"
  const val INIT_FAILED = "SPEAKER_EMBEDDING_INIT_FAILED"
  const val COMPUTE_FAILED = "SPEAKER_EMBEDDING_COMPUTE_FAILED"
  const val MANAGER_FAILED = "SPEAKER_EMBEDDING_MANAGER_FAILED"
  const val BUFFER_NOT_FOUND = "SPEAKER_EMBEDDING_BUFFER_NOT_FOUND"
  const val INVALID_ARGUMENT = "SPEAKER_EMBEDDING_INVALID_ARGUMENT"
  const val CANCELLED = "SPEAKER_EMBEDDING_CANCELLED"
  const val OUT_OF_MEMORY = "SPEAKER_EMBEDDING_OUT_OF_MEMORY"
  const val DESTROY_FAILED = "SPEAKER_EMBEDDING_DESTROY_FAILED"

  /** The native code of a use of an extractor or manager without a usable engine. */
  const val INSTANCE_NOT_FOUND = "SPEAKER_EMBEDDING_INSTANCE_NOT_FOUND"
}
