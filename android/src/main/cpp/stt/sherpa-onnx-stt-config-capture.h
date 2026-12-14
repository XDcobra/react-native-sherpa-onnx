#pragma once

/**
 * Host tests only (SHERPAONNX_STT_CONFIG_CAPTURE_HOST_TEST): a hook that sees the sherpa-onnx
 * config each attempt hands to OfflineRecognizer::Create / OnlineRecognizer::Create, so a test can
 * compare the configs of both init paths. Compiled out of every app build.
 */

#include "sherpa-onnx/c-api/cxx-api.h"

#ifdef SHERPAONNX_STT_CONFIG_CAPTURE_HOST_TEST
#include <functional>

namespace sherpaonnx {
/** Host tests only: sees the config each attempt hands to OfflineRecognizer::Create. */
inline std::function<void(const sherpa_onnx::cxx::OfflineRecognizerConfig&)>& SttOfflineConfigCaptureForTesting() {
    static std::function<void(const sherpa_onnx::cxx::OfflineRecognizerConfig&)> fn;
    return fn;
}
#define SHERPAONNX_STT_CAPTURE_CONFIG(c) \
    do { \
        if (::sherpaonnx::SttOfflineConfigCaptureForTesting()) ::sherpaonnx::SttOfflineConfigCaptureForTesting()(c); \
    } while (0)
/** Host tests only: sees the config each attempt hands to OnlineRecognizer::Create. */
inline std::function<void(const sherpa_onnx::cxx::OnlineRecognizerConfig&)>& SttOnlineConfigCaptureForTesting() {
    static std::function<void(const sherpa_onnx::cxx::OnlineRecognizerConfig&)> fn;
    return fn;
}
#define SHERPAONNX_STT_CAPTURE_ONLINE_CONFIG(c) \
    do { \
        if (::sherpaonnx::SttOnlineConfigCaptureForTesting()) ::sherpaonnx::SttOnlineConfigCaptureForTesting()(c); \
    } while (0)
}  // namespace sherpaonnx
#else
#define SHERPAONNX_STT_CAPTURE_CONFIG(c) ((void)0)
#define SHERPAONNX_STT_CAPTURE_ONLINE_CONFIG(c) ((void)0)
#endif
