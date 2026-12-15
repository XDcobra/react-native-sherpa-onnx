#ifndef SHERPA_ONNX_DETECT_JNI_COMMON_H
#define SHERPA_ONNX_DETECT_JNI_COMMON_H

#include <jni.h>
#include "jni/jni_common.h"
#include "jni/jni_put.h"
#include <string>
#include <vector>

#include "sherpa-onnx-common.h"
#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-model-detect-helper.h"
#include "sherpa-onnx-validate-custom-types.h"

#include <map>

namespace sherpaonnx {

jobject BuildCustomValidationResultMap(
    JNIEnv* env,
    const CustomModelValidationResult& result
);

jobject BuildCustomPathRequirementsMap(
    JNIEnv* env,
    const CustomModelPathRequirements& requirements
);

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_DETECT_JNI_COMMON_H
