#include "sherpa-onnx-separation-wrapper.h"
#include "../common/SoReleaseNoThrow.h"
#include "../ort/NativeRunGuard.h"
#include "../ort/ProviderError.h"
#include "../ort/ProviderLadder.h"

#include <vector>

#include "sherpa-onnx-model-detect.h"
#include "sherpa-onnx-validate-separation.h"
#include "../ort/NativeRunGuard.h"
#include "../ort/OomInjection.h"
#include "SeparationProgressThrottle.h"

#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <new>
#include <optional>
#include <string>

#include "sherpa-onnx/c-api/c-api.h"

#ifdef __ANDROID__
#include <android/log.h>
#define SEPARATION_LOG_TAG "SherpaOnnxSeparation"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, SEPARATION_LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, SEPARATION_LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, SEPARATION_LOG_TAG, __VA_ARGS__)
#elif defined(__APPLE__)
// Prefer fprintf over os_log with printf "%s" — os_log does not accept printf
// style %s and can crash during initializeSeparation on iOS.
#define LOGI(...)                                                          \
  do {                                                                     \
    std::fprintf(stderr, "[SherpaOnnxSeparation] ");                       \
    std::fprintf(stderr, __VA_ARGS__);                                     \
    std::fprintf(stderr, "\n");                                            \
  } while (0)
#define LOGW(...) LOGI(__VA_ARGS__)
#define LOGE(...) LOGI(__VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#define LOGW(...) ((void)0)
#define LOGE(...) ((void)0)
#endif

namespace sherpaonnx {
namespace {

struct SeparationSherpaConfig {
    SherpaOnnxOfflineSourceSeparationConfig config{};
    std::string vocals;
    std::string accompaniment;
    std::string uvrModel;
    std::string provider;
};

SeparationSherpaConfig BuildSherpaConfig(
    SeparationModelKind kind,
    const SeparationModelPaths& paths,
    int32_t numThreads,
    const std::string& provider,
    bool debug
) {
    SeparationSherpaConfig bundle;
    std::memset(&bundle.config, 0, sizeof(bundle.config));

    bundle.config.model.num_threads = numThreads;
    bundle.config.model.debug = debug ? 1 : 0;
    // Always an explicit provider (the resolved config has one): leaving nullptr relies on C-API
    // defaults but makes debugging harder across Android/iOS.
    bundle.provider = provider;
    bundle.config.model.provider = bundle.provider.c_str();

    switch (kind) {
        case SeparationModelKind::kSpleeter:
            bundle.vocals = paths.vocals;
            bundle.accompaniment = paths.accompaniment;
            bundle.config.model.spleeter.vocals = bundle.vocals.c_str();
            bundle.config.model.spleeter.accompaniment = bundle.accompaniment.c_str();
            break;
        case SeparationModelKind::kUvr:
            bundle.uvrModel = paths.model;
            bundle.config.model.uvr.model = bundle.uvrModel.c_str();
            break;
        default:
            break;
    }
    return bundle;
}

std::vector<float> DownmixStemToMono(const SherpaOnnxSourceSeparationStem& stem) {
    if (stem.num_channels <= 0 || stem.samples == nullptr || stem.n <= 0) {
        return {};
    }
    if (stem.num_channels == 1) {
        return {stem.samples[0], stem.samples[0] + stem.n};
    }
    const int32_t n = stem.n;
    for (int32_t c = 1; c < stem.num_channels; ++c) {
        if (stem.samples[c] == nullptr) {
            return {};
        }
    }
    std::vector<float> mono(static_cast<size_t>(n));
    const float invChannels = 1.0f / static_cast<float>(stem.num_channels);
    for (int32_t i = 0; i < n; ++i) {
        float sum = 0.0f;
        for (int32_t c = 0; c < stem.num_channels; ++c) {
            sum += stem.samples[c][i];
        }
        mono[static_cast<size_t>(i)] = sum * invChannels;
    }
    return mono;
}

SeparationProcessResult ToSeparationProcessResult(
    const SherpaOnnxSourceSeparationOutput* output
) {
    SeparationProcessResult result;
    if (output == nullptr || output->stems == nullptr || output->num_stems <= 0) {
        result.error = "Source separation produced no stems";
        return result;
    }

    result.stems.reserve(static_cast<size_t>(output->num_stems));
    for (int32_t s = 0; s < output->num_stems; ++s) {
        SeparationStemAudio audio;
        audio.sampleRate = output->sample_rate;
        audio.samples = DownmixStemToMono(output->stems[s]);
        if (audio.samples.empty()) {
            result.success = false;
            result.error = "Stem channel length mismatch during mono downmix";
            result.stems.clear();
            return result;
        }
        result.stems.push_back(std::move(audio));
    }
    result.success = !result.stems.empty();
    if (!result.success && result.error.empty()) {
        result.error = "Source separation produced no stems";
    }
    return result;
}

}  // namespace

bool SeparationEngineConfigInvariants(const SeparationEngineConfig& config, std::string* error) {
    const SeparationModelKind kind = ParseSeparationModelType(config.modelType);
    if (kind == SeparationModelKind::kUnknown) {
        *error = "Separation engine config: modelType must be " + SeparationModelKindChoices();
        return false;
    }
    const SeparationValidationResult validation =
        ValidateSeparationPaths(kind, config.paths, "the engine config");
    if (!validation.ok) {
        *error = validation.error;
        return false;
    }
    const char* broken = nullptr;
    if (config.numThreads < 1) broken = "numThreads >= 1";
    else if (config.provider.empty()) broken = "a provider";
    if (broken != nullptr) {
        *error = std::string("Separation engine config breaks an invariant (") + broken + ")";
        return false;
    }
    return true;
}

class SeparationWrapper::Impl {
public:
    bool initialized = false;
    /** The execution provider that runs (the attempt that created the engine). */
    std::string executionProvider = "cpu";
    const SherpaOnnxOfflineSourceSeparation* separation = nullptr;
    /** The engine has no lock of its own: one process call at a time per engine. */
    std::mutex runMutex;
};

SeparationWrapper::SeparationWrapper() : pImpl(std::make_unique<Impl>()) {}

SeparationWrapper::~SeparationWrapper() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

SeparationInitializeResult SeparationWrapper::initialize(const SeparationEngineConfig& config) {
    SeparationInitializeResult result;
    if (pImpl->initialized) {
        release();
    }
    // The config is resolved (ResolveSeparationInit, or a caller that builds it itself): its
    // invariants are checked, never clamped or detected again.
    std::string invalid;
    if (!SeparationEngineConfigInvariants(config, &invalid)) {
        result.error = invalid;
        LOGE("initialize failed: %s", result.error.c_str());
        return result;
    }
    const SeparationModelKind kind = ParseSeparationModelType(config.modelType);
    result.modelType = SeparationModelKindToString(kind);
    result.detectedModels = config.detectedModels;

    auto engineConfig = BuildSherpaConfig(kind, config.paths, config.numThreads, config.provider, config.debug);
    LOGI(
        "initialize: modelType=%s threads=%d debug=%d provider=%s "
        "vocals=%s accompaniment=%s uvr=%s",
        result.modelType.c_str(),
        config.numThreads,
        config.debug ? 1 : 0,
        engineConfig.provider.c_str(),
        engineConfig.vocals.c_str(),
        engineConfig.accompaniment.c_str(),
        engineConfig.uvrModel.c_str()
    );
    auto ladder = sherpa_onnx::RunProviderLadder(
        config.provider, "separation",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
            engineConfig.provider = step.engine_provider;
            engineConfig.config.model.provider = engineConfig.provider.c_str();
            if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOfflineSourceSeparation", error, [&] {
                    SHERPAONNX_INJECT_OOM("separation", kInit);
                    pImpl->separation =
                        SherpaOnnxCreateOfflineSourceSeparation(&engineConfig.config);
                })) {
                pImpl->separation = nullptr;
                return false;
            }
            if (pImpl->separation == nullptr) {
                *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOfflineSourceSeparation");
                return false;
            }
            return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    result.providerReport = ladder.ReportJson();
    result.providerAttempts = std::move(ladder.attempts);
    if (!ladder.ok) {
        result.error = ladder.error;
        result.outOfMemory = ladder.out_of_memory;
        result.providerFailed = ladder.provider_failed;
        LOGE("initialize failed: %s", result.error.c_str());
        return result;
    }
    pImpl->executionProvider = ladder.execution_provider;
    result.executionProvider = ladder.execution_provider;

    pImpl->initialized = true;
    result.success = true;
    result.sampleRate = SherpaOnnxOfflineSourceSeparationGetOutputSampleRate(pImpl->separation);
    result.numStems = SherpaOnnxOfflineSourceSeparationGetNumberOfStems(pImpl->separation);
    LOGI(
        "initialize ok: sampleRate=%d numStems=%d",
        result.sampleRate,
        result.numStems
    );
    return result;
}

SeparationProcessResult SeparationWrapper::processMonoSamples(
    const float* monoSamples,
    int32_t numSamples,
    int32_t sampleRate,
    const SeparationProgressFn& onProgress
) {
    SeparationProcessResult result;
    if (!pImpl->initialized || pImpl->separation == nullptr) {
        result.error = "Separation engine is not initialized";
        return result;
    }
    if (monoSamples == nullptr || numSamples <= 0) {
        result.error = "Input audio is empty";
        return result;
    }
    if (sampleRate <= 0) {
        result.error = "Invalid input sample rate";
        return result;
    }
    std::lock_guard<std::mutex> runLock(pImpl->runMutex);

    // The engine throws (Ort::Exception, std::bad_alloc ...) from Process; a C++
    // exception must not leave the wrapper. The output is released on every path.
    struct OutputOwner {
        const SherpaOnnxSourceSeparationOutput* output = nullptr;
        ~OutputOwner() {
            if (output != nullptr) SherpaOnnxDestroySourceSeparationOutput(output);
        }
    } owner;
    bool nullOutput = false;
    const bool ran = GuardNativeRunResult(
        "SherpaOnnxOfflineSourceSeparationProcessWithCallback", &result, [&] {
            SHERPAONNX_INJECT_OOM("separation", kRun);
            // Spleeter's native path always reads channel 0 and 1; mono input alone
            // triggers SHERPA_ONNX_EXIT inside sherpa-onnx. UVR tolerates missing ch1.
            // Right channel is a copy; left is the caller view (read-only during Process).
            std::vector<float> stereoRight(monoSamples, monoSamples + numSamples);
            const float* channels[] = {monoSamples, stereoRight.data()};
            constexpr int32_t kNumChannels = 2;
            LOGI(
                "processMonoSamples: numSamples=%d sampleRate=%d channels=%d (mono upmixed to stereo)",
                numSamples,
                sampleRate,
                kNumChannels
            );
            // Upstream reports per chunk (UVR) or per 512-frame chunk (Spleeter) and ignores the
            // callback's return value: progress only, the pass cannot be cancelled from here.
            SeparationProgressThrottle throttle(onProgress);
            owner.output = SherpaOnnxOfflineSourceSeparationProcessWithCallback(
                pImpl->separation, channels, kNumChannels, numSamples, sampleRate,
                [](int32_t done, int32_t total, void* arg) -> int32_t {
                    static_cast<SeparationProgressThrottle*>(arg)->Report(done, total);
                    return 0;
                },
                &throttle
            );
            if (owner.output == nullptr) {
                nullOutput = true;
                return;
            }
            result = ToSeparationProcessResult(owner.output);
        }
    );
    if (!ran) {
        // Does not cover OS low-memory kills or hard native aborts.
        result.success = false;
        result.stems.clear();
        // ONNX Runtime Run / execution-provider errors (Ort::Exception): under a
        // provider other than cpu SEPARATION_PROVIDER_FAILED; out of memory keeps
        // its code on every provider.
        if (!result.outOfMemory) {
            result.errorCode =
                sherpa_onnx::ProviderFailedCode("SEPARATION", pImpl->executionProvider);
        }
        if (!result.errorCode.empty()) {
            result.error = sherpa_onnx::ProviderFailedMessage(result.error, pImpl->executionProvider);
        }
        LOGE("processMonoSamples failed: %s", result.error.c_str());
        return result;
    }
    if (nullOutput) {
        result.error = "Source separation processing failed";
        LOGE("processMonoSamples failed: native Process returned null");
        return result;
    }
    if (result.success) {
        LOGI(
            "processMonoSamples ok: stems=%zu",
            result.stems.size()
        );
    } else {
        LOGE("processMonoSamples failed: %s", result.error.c_str());
    }
    return result;
}

SeparationProcessResult SeparationWrapper::processMonoSamples(
    const std::vector<float>& monoSamples,
    int32_t sampleRate,
    const SeparationProgressFn& onProgress
) {
    return processMonoSamples(monoSamples.empty() ? nullptr : monoSamples.data(),
                              static_cast<int32_t>(monoSamples.size()), sampleRate, onProgress);
}

int32_t SeparationWrapper::getSampleRate() const {
    if (!pImpl->initialized || pImpl->separation == nullptr) return 0;
    return SherpaOnnxOfflineSourceSeparationGetOutputSampleRate(pImpl->separation);
}

int32_t SeparationWrapper::getNumStems() const {
    if (!pImpl->initialized || pImpl->separation == nullptr) return 0;
    return SherpaOnnxOfflineSourceSeparationGetNumberOfStems(pImpl->separation);
}

bool SeparationWrapper::isInitialized() const { return pImpl->initialized; }

const std::string& SeparationWrapper::executionProvider() const {
    return pImpl->executionProvider;
}

void SeparationWrapper::release() {
    if (pImpl->separation != nullptr) {
        LOGI("release: destroying separation engine");
        SherpaOnnxDestroyOfflineSourceSeparation(pImpl->separation);
        pImpl->separation = nullptr;
    }
    pImpl->initialized = false;
}

}  // namespace sherpaonnx
