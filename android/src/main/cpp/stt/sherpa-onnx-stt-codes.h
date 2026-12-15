/**
 * sherpa-onnx-stt-codes.h
 *
 * The STT code row, one for the whole module: the offline engine and the streaming engine answer
 * the same code for the same condition (kind -> code table in common/init/SoInitError.h). The
 * bridges (Kotlin, ObjC++) reject with `kSttCodes.codeFor(error.kind)` and write no init or
 * instance code of their own.
 */

#ifndef SHERPA_ONNX_STT_CODES_H
#define SHERPA_ONNX_STT_CODES_H

#include "init/SoInitError.h"

namespace sherpaonnx {

inline constexpr SoModuleCodes kSttCodes{
    "STT_INVALID_ARGUMENT", "STT_INIT_FAILED",   "STT_OUT_OF_MEMORY",
    "STT_PROVIDER_FAILED",  "STT_INSTANCE_BUSY", "STT_INSTANCE_NOT_FOUND",
    "STT_DESTROY_FAILED",
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_STT_CODES_H
