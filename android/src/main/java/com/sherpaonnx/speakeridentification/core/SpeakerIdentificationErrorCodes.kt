package com.sherpaonnx.speakeridentification.core

/**
 * The speaker identification codes the Kotlin bridge rejects and fails with itself. Mirror of the
 * C++ speaker-embedding/speaker-identification-codes.h (the iOS bridge uses it). Speaker
 * identification runs on the speaker embedding engines, so their instance and compute codes stay
 * SPEAKER_EMBEDDING_* (the code rows of sherpa-onnx-speaker-embedding-init.h).
 */
internal object SpeakerIdentificationErrorCodes {
  const val INVALID_ARGUMENT = "SPEAKER_IDENTIFICATION_INVALID_ARGUMENT"
  const val INSTANCE_NOT_FOUND = "SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND"
  const val MANAGER_NOT_FOUND = "SPEAKER_IDENTIFICATION_MANAGER_NOT_FOUND"
  const val PIPELINE_ALREADY_RUNNING = "SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING"
  const val LABEL_FAILED = "SPEAKER_IDENTIFICATION_LABEL_FAILED"
  const val OUT_OF_MEMORY = "SPEAKER_IDENTIFICATION_OUT_OF_MEMORY"
}
