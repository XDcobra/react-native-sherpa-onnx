/**
 * sherpa-onnx-tts-codes.h
 *
 * The public TTS error codes of the init and instance rules (the row of SoModuleCodes, see
 * common/init/SoInitError.h) and of the generation option rules. Header-only.
 */

#ifndef SHERPA_ONNX_TTS_CODES_H
#define SHERPA_ONNX_TTS_CODES_H

#include "init/SoInitError.h"

namespace sherpaonnx {

/** The TTS codes of each SoInitErrorKind (common/init/SoInitError.h). */
inline constexpr SoModuleCodes kTtsCodes{
    "TTS_INVALID_ARGUMENT", "TTS_INIT_FAILED",   "TTS_OUT_OF_MEMORY",
    "TTS_PROVIDER_FAILED",  "TTS_INSTANCE_BUSY", "TTS_INSTANCE_NOT_FOUND",
    "TTS_DESTROY_FAILED",
};

/** A generation option the model type does not honor (numSteps). */
inline constexpr const char* kTtsNumStepsUnsupported = "TTS_NUM_STEPS_UNSUPPORTED";
/** numSteps of a model type that only runs with reference audio (Zipvoice, Pocket). */
inline constexpr const char* kTtsNumStepsRequiresVoiceClone = "TTS_NUM_STEPS_REQUIRES_VOICE_CLONE";
/** Voice cloning in a live pipeline of a model type other than Pocket. */
inline constexpr const char* kTtsPipelineVoiceCloneUnsupported = "TTS_PIPELINE_VOICE_CLONE_UNSUPPORTED";

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_TTS_CODES_H
