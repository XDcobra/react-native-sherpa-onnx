/**
 * speaker-identification-codes.h
 *
 * The codes the speaker identification live bridges reject and fail with (iOS bridge and workers,
 * mirrored by the Kotlin SpeakerIdentificationErrorCodes). Speaker identification runs on the
 * speaker embedding engines, so their instance and compute codes stay SPEAKER_EMBEDDING_* (the
 * shared code rows in sherpa-onnx-speaker-embedding-init.h); these are the codes of the
 * identification pipeline itself. Header-only.
 */

#ifndef SHERPA_ONNX_SPEAKER_IDENTIFICATION_CODES_H
#define SHERPA_ONNX_SPEAKER_IDENTIFICATION_CODES_H

namespace sherpaonnx::speaker_identification {

inline constexpr const char* kErrInvalidArgument = "SPEAKER_IDENTIFICATION_INVALID_ARGUMENT";
/** The embedding extractor of a live start has no usable engine. */
inline constexpr const char* kErrInstanceNotFound = "SPEAKER_IDENTIFICATION_INSTANCE_NOT_FOUND";
/** The embedding manager of a live start has no usable engine. */
inline constexpr const char* kErrManagerNotFound = "SPEAKER_IDENTIFICATION_MANAGER_NOT_FOUND";
inline constexpr const char* kErrPipelineAlreadyRunning = "SPEAKER_IDENTIFICATION_PIPELINE_ALREADY_RUNNING";
/** A live pipeline failed to start or a labeling run failed. */
inline constexpr const char* kErrLabelFailed = "SPEAKER_IDENTIFICATION_LABEL_FAILED";
inline constexpr const char* kErrOutOfMemory = "SPEAKER_IDENTIFICATION_OUT_OF_MEMORY";

}  // namespace sherpaonnx::speaker_identification

#endif  // SHERPA_ONNX_SPEAKER_IDENTIFICATION_CODES_H
