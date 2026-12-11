#include "sherpa-onnx-enhancement-wrapper.h"
#include "../ort/OomInjection.h"

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-enhancement.h"
#include "../ort/NativeRunGuard.h"
#include "../ort/ProviderError.h"
#include "../ort/ProviderLadder.h"
#include "onnx-model-metadata.h"

#include <vector>

#include <cstdio>
#include <cstring>
#include <functional>
#include <optional>
#include <string>

#include "sherpa-onnx/c-api/c-api.h"

#ifdef __ANDROID__
#include <android/log.h>
#define ENH_LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:init", __VA_ARGS__)
#define ENH_LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:init", __VA_ARGS__)
#elif defined(__APPLE__)
#define ENH_LOGI(...)                                                 \
  do {                                                                \
    std::fprintf(stderr, "[SherpaOnnx:init] ");                       \
    std::fprintf(stderr, __VA_ARGS__);                                \
    std::fprintf(stderr, "\n");                                       \
  } while (0)
#define ENH_LOGE(...) ENH_LOGI(__VA_ARGS__)
#else
#define ENH_LOGI(...) ((void)0)
#define ENH_LOGE(...) ((void)0)
#endif

namespace sherpaonnx {
namespace {

std::string EnhancementKindToString(EnhancementModelKind kind) {
    switch (kind) {
        case EnhancementModelKind::kGtcrn:
            return "gtcrn";
        case EnhancementModelKind::kDpdfNet:
            return "dpdfnet";
        case EnhancementModelKind::kVoxLock:
            return "voxlock";
        default:
            return "unknown";
    }
}

EnhancementModelKind ParseEnhancementModelTypeFromString(
    const std::string& modelType
) {
    if (modelType == "gtcrn") return EnhancementModelKind::kGtcrn;
    if (modelType == "dpdfnet") return EnhancementModelKind::kDpdfNet;
    if (modelType == "voxlock") return EnhancementModelKind::kVoxLock;
    return EnhancementModelKind::kUnknown;
}

std::string PathBaseName(const std::string& path) {
    const auto pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::string RequestedProvider(const std::optional<std::string>& provider) {
    return (provider.has_value() && !provider->empty()) ? *provider : "cpu";
}

struct DenoiserOwnedStrings {
    std::string model;
    std::string enrollModel;
    std::string chunkModel;
    std::string provider;
};

void FillModelConfig(
    SherpaOnnxOfflineSpeechDenoiserModelConfig& model,
    EnhancementModelKind kind,
    const EnhancementModelPaths& paths,
    int32_t numThreads,
    const std::optional<std::string>& provider,
    bool debug,
    DenoiserOwnedStrings& owned
) {
    std::memset(&model, 0, sizeof(model));
    model.num_threads = numThreads;
    model.debug = debug ? 1 : 0;
    owned.provider = RequestedProvider(provider);
    model.provider = owned.provider.c_str();
    owned.model = paths.model;
    owned.enrollModel = paths.enrollModel;
    owned.chunkModel = paths.chunkModel;
    switch (kind) {
        case EnhancementModelKind::kGtcrn:
            model.gtcrn.model = owned.model.c_str();
            break;
        case EnhancementModelKind::kDpdfNet:
            model.dpdfnet.model = owned.model.c_str();
            break;
        case EnhancementModelKind::kVoxLock:
            model.voxlock.enroll_model = owned.enrollModel.c_str();
            model.voxlock.chunk_model = owned.chunkModel.c_str();
            ENH_LOGI(
                "enhancement Fill kind=voxlock enroll=%s chunk=%s voice_sample=empty",
                PathBaseName(owned.enrollModel).c_str(),
                PathBaseName(owned.chunkModel).c_str()
            );
            break;
        default:
            break;
    }
}

// voice_sample_seconds of the VoxLock enroll model's metadata (read from the file without ONNX
// Runtime), 0 when it cannot be read. Only used to classify a failed setVoiceSample.
int32_t ReadVoxLockVoiceSampleSeconds(const std::string& enrollModelPath) {
    if (enrollModelPath.empty()) return 0;
    const int32_t seconds =
        model_detect::ReadOnnxMetadataInt(enrollModelPath, "voice_sample_seconds", 0);
    return seconds > 0 ? seconds : 0;
}

/**
 * runsOrt: the engine runs ONNX Runtime in setVoiceSample (the online denoiser encodes the sample
 * with the enroll model); the offline one only stores it, so a failure there is never a provider
 * failure. voiceSampleSeconds: the model's voice_sample_seconds, 0 when it cannot be read.
 */
SetVoiceSampleResult CallSetVoiceSample(
    const char* streamKind,
    const std::string& modelKind,
    const std::string& executionProvider,
    bool initialized,
    int32_t modelSampleRate,
    bool runsOrt,
    const std::function<int32_t()>& voiceSampleSeconds,
    const std::function<int32_t(const float*, int32_t, int32_t)>& nativeCall,
    const float* samples,
    int32_t n,
    int32_t sampleRate
) {
    auto log = [&](const char* ok, const char* reason, int32_t preparedLength) {
        ENH_LOGI(
            "%s setVoiceSample kind=%s n=%d inRate=%d preparedLength=%d ok=%s reason=%s",
            streamKind,
            modelKind.empty() ? "unknown" : modelKind.c_str(),
            n,
            sampleRate,
            preparedLength,
            ok,
            reason
        );
    };
    auto engineFailed = [&](SetVoiceSampleResult* r) {
        r->engineFailed = true;
        if (runsOrt) {
            r->errorCode = sherpa_onnx::ProviderFailedCode("ENHANCEMENT", executionProvider);
            if (!r->errorCode.empty()) {
                r->error = sherpa_onnx::ProviderFailedMessage(r->error, executionProvider);
            }
        }
    };

    SetVoiceSampleResult result;
    if (!initialized) {
        log("false", "not-initialized", 0);
        result.error = "Enhancement instance is not initialized";
        return result;
    }
    if (samples == nullptr || n <= 0 || sampleRate <= 0) {
        log("false", "empty-pcm", 0);
        result.error = "Voice sample PCM is empty";
        return result;
    }
    if (modelKind != "voxlock") {
        log("false", "not-voxlock", 0);
        result.error = "setVoiceSample is only supported for VoxLock";
        return result;
    }

    int32_t rc = 0;
    (void)sherpa_onnx::TakeAllocationFailure();
    if (!GuardNativeRunResult("setVoiceSample", &result, [&] {
            SHERPAONNX_INJECT_OOM("enhancement", kRun);
            rc = nativeCall(samples, n, sampleRate);
        })) {
        log("false", "exception", 0);
        if (!result.outOfMemory) engineFailed(&result);
        return result;
    }
    if (rc != 0) {
        // The C API returns -1 for a too short sample (it logs the reason) and also when the
        // preparation threw (out of memory, a failed resample).
        if (sherpa_onnx::TakeAllocationFailure()) {
            log("false", "out-of-memory", 0);
            result.outOfMemory = true;
            result.error = "out of memory while preparing the VoxLock voice sample";
            return result;
        }
        // Too short when it is below the model's voice_sample_seconds at the model rate (up to
        // the resampler's rounding), else the engine failed.
        const int32_t seconds = modelSampleRate > 0 ? voiceSampleSeconds() : 0;
        if (seconds > 0) {
            const int64_t requiredLength = static_cast<int64_t>(modelSampleRate) * seconds;
            const int64_t expectedLength = static_cast<int64_t>(n) * modelSampleRate / sampleRate;
            if (expectedLength <= requiredLength + 16) {
                log("false", "too-short", 0);
                result.error = "VoxLock voice sample is too short after resample (need " +
                               std::to_string(seconds) + " seconds)";
                return result;
            }
        }
        log("false", "engine-failed", 0);
        result.error = "The engine could not prepare the VoxLock voice sample (see its log)";
        engineFailed(&result);
        return result;
    }

    log("true", "stored", 0);
    result.success = true;
    return result;
}

// Owns the C-API result so it is released even when copying it throws.
struct DenoisedAudioOwner {
    const SherpaOnnxDenoisedAudio* audio;
    ~DenoisedAudioOwner() {
        if (audio != nullptr) SherpaOnnxDestroyDenoisedAudio(audio);
    }
};

EnhancedAudioResult FromDenoisedAudio(const SherpaOnnxDenoisedAudio* audio) {
    EnhancedAudioResult out;
    if (audio == nullptr) {
        return out;
    }
    DenoisedAudioOwner owner{audio};
    if (audio->samples != nullptr && audio->n > 0) {
        out.samples.assign(audio->samples, audio->samples + audio->n);
    }
    out.sampleRate = audio->sample_rate;
    return out;
}

// Runs one denoiser call. A C++ exception from the engine (an ONNX Runtime
// Run error, an execution-provider failure, out of memory) becomes
// EnhancedAudioResult::error instead of terminating the process.
template <class F>
EnhancedAudioResult GuardedDenoise(const char* operation, const std::string& executionProvider,
                                   F&& run) {
    EnhancedAudioResult out;
    if (!GuardNativeRunResult(operation, &out, [&] {
            SHERPAONNX_INJECT_OOM("enhancement", kRun);
            out = FromDenoisedAudio(run());
        })) {
        out.samples.clear();
        out.sampleRate = 0;
        if (!out.outOfMemory) {
            out.errorCode = sherpa_onnx::ProviderFailedCode("ENHANCEMENT", executionProvider);
        }
        if (!out.errorCode.empty()) {
            out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider);
        }
        ENH_LOGE("%s", out.error.c_str());
    }
    return out;
}

}  // namespace

class EnhancementWrapper::Impl {
public:
    bool initialized = false;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
    const SherpaOnnxOfflineSpeechDenoiser* denoiser = nullptr;
    DenoiserOwnedStrings owned;
    std::string modelKind;

    void destroy() {
        if (denoiser != nullptr) {
            SherpaOnnxDestroyOfflineSpeechDenoiser(denoiser);
            denoiser = nullptr;
        }
        initialized = false;
        owned = {};
        modelKind.clear();
    }
};

EnhancementWrapper::EnhancementWrapper() : pImpl(std::make_unique<Impl>()) {}

EnhancementWrapper::~EnhancementWrapper() { release(); }

EnhancementInitializeResult EnhancementWrapper::initialize(
    const std::string& modelDir,
    const std::string& modelType,
    int32_t numThreads,
    const std::optional<std::string>& provider,
    bool debug
) {
    EnhancementInitializeResult result;
    if (pImpl->initialized) {
        release();
    }
    if (modelDir.empty()) {
        result.error = "Enhancement model directory is empty";
        return result;
    }

    auto detect = DetectEnhancementModel(
        std::optional<std::string>(modelDir),
        std::nullopt,
        modelType
    );
    result.detectedModels = detect.detectedModels;
    result.modelType = EnhancementKindToString(detect.selectedKind);
    if (!detect.ok) {
        result.error = detect.error;
        return result;
    }
    SherpaOnnxOfflineSpeechDenoiserConfig config;
    std::memset(&config, 0, sizeof(config));
    FillModelConfig(
        config.model,
        detect.selectedKind,
        detect.paths,
        numThreads,
        provider,
        debug,
        pImpl->owned
    );
    const SherpaOnnxOfflineSpeechDenoiser* created = nullptr;
    const std::string requestedProvider = RequestedProvider(provider);
    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider, "offline enhancement",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
            pImpl->owned.provider = step.engine_provider;
            config.model.provider = pImpl->owned.provider.c_str();
            if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOfflineSpeechDenoiser", error, [&] {
                    SHERPAONNX_INJECT_OOM("enhancement", kInit);
                    created = SherpaOnnxCreateOfflineSpeechDenoiser(&config);
                })) {
                created = nullptr;
                return false;
            }
            if (created == nullptr) {
                *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOfflineSpeechDenoiser");
                return false;
            }
            return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    result.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
        result.error = ladder.error;
        result.outOfMemory = ladder.out_of_memory;
        ENH_LOGE("%s", result.error.c_str());
        pImpl->owned = {};
        return result;
    }
    pImpl->executionProvider = ladder.execution_provider;
    result.executionProvider = ladder.execution_provider;
    pImpl->denoiser = created;
    pImpl->initialized = true;
    pImpl->modelKind = result.modelType;
    ENH_LOGI("enhancement Create ok");

    result.success = true;
    result.sampleRate = SherpaOnnxOfflineSpeechDenoiserGetSampleRate(created);
    return result;
}

EnhancementInitializeResult EnhancementWrapper::initializeCustom(
    const std::string& modelType,
    const EnhancementModelPaths& paths,
    int32_t numThreads,
    const std::optional<std::string>& provider,
    bool debug
) {
    EnhancementInitializeResult result;
    if (pImpl->initialized) {
        release();
    }

    const EnhancementModelKind selectedKind =
        ParseEnhancementModelTypeFromString(modelType);
    if (selectedKind == EnhancementModelKind::kUnknown) {
        result.error = "Unsupported custom enhancement model type";
        return result;
    }

    auto validation = ValidateEnhancementPaths(selectedKind, paths, "custom");
    if (!validation.ok) {
        result.error = validation.error;
        return result;
    }
    result.modelType = EnhancementKindToString(selectedKind);
    result.detectedModels.push_back({result.modelType, "custom"});
    SherpaOnnxOfflineSpeechDenoiserConfig config;
    std::memset(&config, 0, sizeof(config));
    FillModelConfig(
        config.model,
        selectedKind,
        paths,
        numThreads,
        provider,
        debug,
        pImpl->owned
    );
    const SherpaOnnxOfflineSpeechDenoiser* created = nullptr;
    const std::string requestedProvider = RequestedProvider(provider);
    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider, "offline enhancement",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
            pImpl->owned.provider = step.engine_provider;
            config.model.provider = pImpl->owned.provider.c_str();
            if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOfflineSpeechDenoiser", error, [&] {
                    SHERPAONNX_INJECT_OOM("enhancement", kInit);
                    created = SherpaOnnxCreateOfflineSpeechDenoiser(&config);
                })) {
                created = nullptr;
                return false;
            }
            if (created == nullptr) {
                *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOfflineSpeechDenoiser");
                return false;
            }
            return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    result.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
        result.error = ladder.error;
        result.outOfMemory = ladder.out_of_memory;
        ENH_LOGE("%s", result.error.c_str());
        pImpl->owned = {};
        return result;
    }
    pImpl->executionProvider = ladder.execution_provider;
    result.executionProvider = ladder.execution_provider;
    pImpl->denoiser = created;
    pImpl->initialized = true;
    pImpl->modelKind = result.modelType;
    ENH_LOGI("enhancement custom Create ok");

    result.success = true;
    result.sampleRate = SherpaOnnxOfflineSpeechDenoiserGetSampleRate(created);
    return result;
}

EnhancedAudioResult EnhancementWrapper::runSamples(
    const float* samples,
    int32_t numSamples,
    int32_t sampleRate
) {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) {
        return {};
    }
    if (samples == nullptr || numSamples <= 0) {
        return {};
    }
    return GuardedDenoise("SherpaOnnxOfflineSpeechDenoiserRun", pImpl->executionProvider, [&] {
        return SherpaOnnxOfflineSpeechDenoiserRun(
            pImpl->denoiser,
            samples,
            numSamples,
            sampleRate
        );
    });
}

EnhancedAudioResult EnhancementWrapper::runSamples(
    const std::vector<float>& samples,
    int32_t sampleRate
) {
    return runSamples(samples.empty() ? nullptr : samples.data(),
                      static_cast<int32_t>(samples.size()), sampleRate);
}

SetVoiceSampleResult EnhancementWrapper::setVoiceSample(
    const float* samples,
    int32_t numSamples,
    int32_t sampleRate
) {
    return CallSetVoiceSample(
        "enhancement",
        pImpl->modelKind,
        pImpl->executionProvider,
        pImpl->initialized && pImpl->denoiser != nullptr,
        getSampleRate(),
        /*runsOrt=*/false,
        [this] { return ReadVoxLockVoiceSampleSeconds(pImpl->owned.enrollModel); },
        [this](const float* pcm, int32_t n, int32_t sr) {
            return SherpaOnnxOfflineSpeechDenoiserSetVoiceSample(
                pImpl->denoiser, pcm, n, sr
            );
        },
        samples,
        numSamples,
        sampleRate
    );
}

SetVoiceSampleResult EnhancementWrapper::setVoiceSample(
    const std::vector<float>& samples,
    int32_t sampleRate
) {
    return setVoiceSample(samples.empty() ? nullptr : samples.data(),
                          static_cast<int32_t>(samples.size()), sampleRate);
}

int32_t EnhancementWrapper::getSampleRate() const {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) return 0;
    return SherpaOnnxOfflineSpeechDenoiserGetSampleRate(pImpl->denoiser);
}

bool EnhancementWrapper::isInitialized() const { return pImpl->initialized; }

const std::string& EnhancementWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

void EnhancementWrapper::release() { pImpl->destroy(); }

class OnlineEnhancementWrapper::Impl {
public:
    bool initialized = false;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
    const SherpaOnnxOnlineSpeechDenoiser* denoiser = nullptr;
    DenoiserOwnedStrings owned;
    std::string modelKind;

    void destroy() {
        if (denoiser != nullptr) {
            SherpaOnnxDestroyOnlineSpeechDenoiser(denoiser);
            denoiser = nullptr;
        }
        initialized = false;
        owned = {};
        modelKind.clear();
    }
};

OnlineEnhancementWrapper::OnlineEnhancementWrapper()
    : pImpl(std::make_unique<Impl>()) {}

OnlineEnhancementWrapper::~OnlineEnhancementWrapper() { release(); }

EnhancementInitializeResult OnlineEnhancementWrapper::initialize(
    const std::string& modelDir,
    const std::string& modelType,
    int32_t numThreads,
    const std::optional<std::string>& provider,
    bool debug
) {
    EnhancementInitializeResult result;
    if (pImpl->initialized) {
        release();
    }
    if (modelDir.empty()) {
        result.error = "Enhancement model directory is empty";
        return result;
    }

    auto detect = DetectEnhancementModel(
        std::optional<std::string>(modelDir),
        std::nullopt,
        modelType
    );
    result.detectedModels = detect.detectedModels;
    result.modelType = EnhancementKindToString(detect.selectedKind);
    if (!detect.ok) {
        result.error = detect.error;
        return result;
    }
    SherpaOnnxOnlineSpeechDenoiserConfig config;
    std::memset(&config, 0, sizeof(config));
    FillModelConfig(
        config.model,
        detect.selectedKind,
        detect.paths,
        numThreads,
        provider,
        debug,
        pImpl->owned
    );
    const SherpaOnnxOnlineSpeechDenoiser* created = nullptr;
    const std::string requestedProvider = RequestedProvider(provider);
    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider, "online enhancement",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
            pImpl->owned.provider = step.engine_provider;
            config.model.provider = pImpl->owned.provider.c_str();
            if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOnlineSpeechDenoiser", error, [&] {
                    SHERPAONNX_INJECT_OOM("enhancement", kInit);
                    created = SherpaOnnxCreateOnlineSpeechDenoiser(&config);
                })) {
                created = nullptr;
                return false;
            }
            if (created == nullptr) {
                *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOnlineSpeechDenoiser");
                return false;
            }
            return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    result.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
        result.error = ladder.error;
        result.outOfMemory = ladder.out_of_memory;
        ENH_LOGE("%s", result.error.c_str());
        pImpl->owned = {};
        return result;
    }
    pImpl->executionProvider = ladder.execution_provider;
    result.executionProvider = ladder.execution_provider;
    pImpl->denoiser = created;
    pImpl->initialized = true;
    pImpl->modelKind = result.modelType;
    ENH_LOGI("online-enhancement Create ok");

    result.success = true;
    result.sampleRate = SherpaOnnxOnlineSpeechDenoiserGetSampleRate(created);
    result.frameShiftInSamples =
        SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples(created);
    return result;
}

EnhancementInitializeResult OnlineEnhancementWrapper::initializeCustom(
    const std::string& modelType,
    const EnhancementModelPaths& paths,
    int32_t numThreads,
    const std::optional<std::string>& provider,
    bool debug
) {
    EnhancementInitializeResult result;
    if (pImpl->initialized) {
        release();
    }

    const EnhancementModelKind selectedKind =
        ParseEnhancementModelTypeFromString(modelType);
    if (selectedKind == EnhancementModelKind::kUnknown) {
        result.error = "Unsupported custom enhancement model type";
        return result;
    }

    auto validation = ValidateEnhancementPaths(selectedKind, paths, "custom");
    if (!validation.ok) {
        result.error = validation.error;
        return result;
    }
    result.modelType = EnhancementKindToString(selectedKind);
    result.detectedModels.push_back({result.modelType, "custom"});
    SherpaOnnxOnlineSpeechDenoiserConfig config;
    std::memset(&config, 0, sizeof(config));
    FillModelConfig(
        config.model,
        selectedKind,
        paths,
        numThreads,
        provider,
        debug,
        pImpl->owned
    );
    const SherpaOnnxOnlineSpeechDenoiser* created = nullptr;
    const std::string requestedProvider = RequestedProvider(provider);
    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider, "online enhancement",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
            pImpl->owned.provider = step.engine_provider;
            config.model.provider = pImpl->owned.provider.c_str();
            if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOnlineSpeechDenoiser", error, [&] {
                    SHERPAONNX_INJECT_OOM("enhancement", kInit);
                    created = SherpaOnnxCreateOnlineSpeechDenoiser(&config);
                })) {
                created = nullptr;
                return false;
            }
            if (created == nullptr) {
                *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOnlineSpeechDenoiser");
                return false;
            }
            return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    result.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
        result.error = ladder.error;
        result.outOfMemory = ladder.out_of_memory;
        ENH_LOGE("%s", result.error.c_str());
        pImpl->owned = {};
        return result;
    }
    pImpl->executionProvider = ladder.execution_provider;
    result.executionProvider = ladder.execution_provider;
    pImpl->denoiser = created;
    pImpl->initialized = true;
    pImpl->modelKind = result.modelType;
    ENH_LOGI("online-enhancement custom Create ok");

    result.success = true;
    result.sampleRate = SherpaOnnxOnlineSpeechDenoiserGetSampleRate(created);
    result.frameShiftInSamples =
        SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples(created);
    return result;
}

EnhancedAudioResult OnlineEnhancementWrapper::runSamples(
    const float* samples,
    int32_t numSamples,
    int32_t sampleRate
) {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) {
        return {};
    }
    if (samples == nullptr || numSamples <= 0) {
        return {};
    }
    return GuardedDenoise("SherpaOnnxOnlineSpeechDenoiserRun", pImpl->executionProvider, [&] {
        return SherpaOnnxOnlineSpeechDenoiserRun(
            pImpl->denoiser,
            samples,
            numSamples,
            sampleRate
        );
    });
}

EnhancedAudioResult OnlineEnhancementWrapper::runSamples(
    const std::vector<float>& samples,
    int32_t sampleRate
) {
    return runSamples(samples.empty() ? nullptr : samples.data(),
                      static_cast<int32_t>(samples.size()), sampleRate);
}

EnhancedAudioResult OnlineEnhancementWrapper::flush() {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) {
        return {};
    }
    return GuardedDenoise("SherpaOnnxOnlineSpeechDenoiserFlush", pImpl->executionProvider, [&] {
        return SherpaOnnxOnlineSpeechDenoiserFlush(pImpl->denoiser);
    });
}

void OnlineEnhancementWrapper::reset() {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) return;
    std::string ignored;
    GuardNativeRun("SherpaOnnxOnlineSpeechDenoiserReset", &ignored, [&] {
        SherpaOnnxOnlineSpeechDenoiserReset(pImpl->denoiser);
    });
}

SetVoiceSampleResult OnlineEnhancementWrapper::setVoiceSample(
    const float* samples,
    int32_t numSamples,
    int32_t sampleRate
) {
    return CallSetVoiceSample(
        "online-enhancement",
        pImpl->modelKind,
        pImpl->executionProvider,
        pImpl->initialized && pImpl->denoiser != nullptr,
        getSampleRate(),
        /*runsOrt=*/true,
        [this] { return ReadVoxLockVoiceSampleSeconds(pImpl->owned.enrollModel); },
        [this](const float* pcm, int32_t n, int32_t sr) {
            return SherpaOnnxOnlineSpeechDenoiserSetVoiceSample(
                pImpl->denoiser, pcm, n, sr
            );
        },
        samples,
        numSamples,
        sampleRate
    );
}

SetVoiceSampleResult OnlineEnhancementWrapper::setVoiceSample(
    const std::vector<float>& samples,
    int32_t sampleRate
) {
    return setVoiceSample(samples.empty() ? nullptr : samples.data(),
                          static_cast<int32_t>(samples.size()), sampleRate);
}

int32_t OnlineEnhancementWrapper::getSampleRate() const {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) return 0;
    return SherpaOnnxOnlineSpeechDenoiserGetSampleRate(pImpl->denoiser);
}

int32_t OnlineEnhancementWrapper::getFrameShiftInSamples() const {
    if (!pImpl->initialized || pImpl->denoiser == nullptr) return 0;
    return SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples(pImpl->denoiser);
}

bool OnlineEnhancementWrapper::isInitialized() const { return pImpl->initialized; }

const std::string& OnlineEnhancementWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

void OnlineEnhancementWrapper::release() { pImpl->destroy(); }

}  // namespace sherpaonnx
