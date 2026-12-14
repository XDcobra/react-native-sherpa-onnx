/**
 * sherpa-onnx-vad-init.h
 *
 * The one VAD init path of both platforms: from the options the caller sent (an OptionMap, see
 * common/init/SoInitRequest.h) to the resolved engine config. It owns the init mode rules, the
 * model kind parse (the model kind table), the model detection of an auto init (the quantization
 * included), the custom path validation, the defaults and the range rules
 * (sherpa-onnx-vad-init-defaults.h) and every message. The bridges only convert and reject.
 */

#ifndef SHERPA_ONNX_VAD_INIT_H
#define SHERPA_ONNX_VAD_INIT_H

#include "OptionMap.h"
#include "sherpa-onnx-vad-engine-wrapper.h"

#include <string>

namespace sherpaonnx {

struct VadInitResolved {
  /** Every field resolved: kind canonical, path found, scalars defaulted. */
  VadEngineConfig config;
};

/**
 * `options`: initMode, modelDir, modelType, quantization and the VAD scalars (TS names);
 * `modelPaths`: the path map of a custom init. True with `*out` filled; false with `*error` set
 * (an invalid option, a missing input, a detection failure or a model without a model file).
 */
bool ResolveVadInit(const OptionMap& options, const OptionMap& modelPaths, VadInitResolved* out,
                    std::string* error);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_VAD_INIT_H
