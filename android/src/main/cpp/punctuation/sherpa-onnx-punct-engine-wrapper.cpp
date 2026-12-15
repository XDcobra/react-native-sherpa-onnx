#include "sherpa-onnx-punct-engine-wrapper.h"
#include "../common/SoReleaseNoThrow.h"
#include "punct-text-spacing.h"
#include "init/SoRequiredPaths.h"
#include "../ort/NativeRunGuard.h"
#include "../ort/ProviderError.h"
#include "../ort/OomInjection.h"

#include <cstdio>
#include <cstring>
#include <string>

#include "sherpa-onnx/c-api/c-api.h"

#ifdef __ANDROID__
#include <android/log.h>
#define PUNCT_LOGI(...) \
  __android_log_print(ANDROID_LOG_INFO, "SherpaOnnx:punctuation", __VA_ARGS__)
#define PUNCT_LOGE(...) \
  __android_log_print(ANDROID_LOG_ERROR, "SherpaOnnx:punctuation", __VA_ARGS__)
#elif defined(__APPLE__)
#define PUNCT_LOGI(...)                                                \
  do {                                                                 \
    std::fprintf(stderr, "[SherpaOnnx:punctuation] ");                 \
    std::fprintf(stderr, __VA_ARGS__);                                 \
    std::fprintf(stderr, "\n");                                        \
  } while (0)
#define PUNCT_LOGE(...) PUNCT_LOGI(__VA_ARGS__)
#else
#define PUNCT_LOGI(...) ((void)0)
#define PUNCT_LOGE(...) ((void)0)
#endif

namespace sherpaonnx {

bool PunctuationOfflineEngineConfigInvariants(const PunctuationOfflineEngineConfig& config, std::string* error) {
  if (config.ctTransformerPath.empty()) {
    *error = FormatMissingRequiredKeys("Punctuation engine config", "the engine config", {"ct_transformer"});
    return false;
  }
  const char* broken = nullptr;
  if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Punctuation engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

bool PunctuationOnlineEngineConfigInvariants(const PunctuationOnlineEngineConfig& config, std::string* error) {
  std::vector<std::string> missing;
  if (config.cnnBilstmPath.empty()) missing.push_back("cnn_bilstm");
  if (config.bpeVocabPath.empty()) missing.push_back("bpe_vocab");
  if (!missing.empty()) {
    *error = FormatMissingRequiredKeys("Punctuation engine config", "the engine config", missing);
    return false;
  }
  const char* broken = nullptr;
  if (config.numThreads < 1) broken = "numThreads >= 1";
  else if (config.provider.empty()) broken = "a provider";
  if (broken != nullptr) {
    *error = std::string("Punctuation engine config breaks an invariant (") + broken + ")";
    return false;
  }
  return true;
}

// --- Offline ---

class OfflinePunctuationWrapper::Impl {
 public:
  ~Impl() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

  PunctuationInitializeResult initialize(const PunctuationOfflineEngineConfig& engineConfig) {
    release();
    PunctuationInitializeResult out;
    // The config is resolved (ResolvePunctuationOfflineInit, or a caller that builds it itself):
    // its invariants are checked, never clamped.
    std::string invalid;
    if (!PunctuationOfflineEngineConfigInvariants(engineConfig, &invalid)) {
      out.error = invalid;
      PUNCT_LOGE("offline init fail: %s", out.error.c_str());
      return out;
    }

    ctPath_ = engineConfig.ctTransformerPath;
    provider_ = engineConfig.provider;
    requestedProvider_ = provider_;

    SherpaOnnxOfflinePunctuationConfig config;
    std::memset(&config, 0, sizeof(config));
    config.model.ct_transformer = ctPath_.c_str();
    config.model.num_threads = engineConfig.numThreads;
    config.model.debug = engineConfig.debug ? 1 : 0;

    auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider_, "offline punctuation",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
          config.model.provider = step.engine_provider.c_str();
          if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOfflinePunctuation", error, [&] {
                SHERPAONNX_INJECT_OOM("punctuation", kInit);
                handle_ = SherpaOnnxCreateOfflinePunctuation(&config);
              })) {
            handle_ = nullptr;
            return false;
          }
          if (handle_ == nullptr) {
            *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOfflinePunctuation");
            return false;
          }
          return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    out.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
      out.error = ladder.error;
      out.outOfMemory = ladder.out_of_memory;
      out.providerFailed = ladder.provider_failed;
      PUNCT_LOGE("offline init fail: %s", out.error.c_str());
      return out;
    }
    out.providerAttempts = std::move(ladder.attempts);
    executionProvider_ = ladder.execution_provider;
    out.executionProvider = executionProvider_;

    out.success = true;
    PUNCT_LOGI("offline init ok model=%s", ctPath_.c_str());
    return out;
  }

  PunctuationAddResult addPunctuation(const std::string& text) {
    PunctuationAddResult out;
    if (handle_ == nullptr) {
      out.error = "Offline punctuation not initialized";
      return out;
    }
    const char* result = nullptr;
    (void)sherpa_onnx::TakeAllocationFailure();
    if (!GuardNativeRunResult("SherpaOfflinePunctuationAddPunct", &out, [&] {
          SHERPAONNX_INJECT_OOM("punctuation", kRun);
          result = SherpaOfflinePunctuationAddPunct(handle_, text.c_str());
        })) {
      PUNCT_LOGE("offline addPunct fail: %s", out.error.c_str());
      if (!out.outOfMemory) {
        out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
      }
      if (!out.errorCode.empty()) {
        out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
      }
      return out;
    }
    if (result == nullptr) {
      // sherpa-onnx catches the run's exception and returns null: an allocation that
      // failed through operator new is out of memory, anything else a failed run.
      if (sherpa_onnx::TakeAllocationFailure()) {
        out.outOfMemory = true;
        out.error = "SherpaOfflinePunctuationAddPunct failed: out of memory";
      } else {
        out.error = sherpaonnx::NativeRunNullMessage("SherpaOfflinePunctuationAddPunct");
        out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
        if (!out.errorCode.empty()) {
          out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
        }
      }
      PUNCT_LOGE("offline addPunct fail: %s", out.error.c_str());
      return out;
    }
    // The model can write a mark without the space that followed the word
    // ("going?to"); keep the input's word breaks.
    out.text = punct_text::RestoreInputWordBreaks(text, result);
    SherpaOfflinePunctuationFreeText(result);
    out.success = true;
    return out;
  }

  bool isInitialized() const { return handle_ != nullptr; }

  void release() {
    if (handle_ != nullptr) {
      SherpaOnnxDestroyOfflinePunctuation(handle_);
      handle_ = nullptr;
      PUNCT_LOGI("offline released");
    }
  }

 private:
  const SherpaOnnxOfflinePunctuation* handle_ = nullptr;
  std::string ctPath_;
  std::string provider_;

 public:
  std::string requestedProvider_;
  std::string executionProvider_ = "cpu";
};

OfflinePunctuationWrapper::OfflinePunctuationWrapper()
    : pImpl(std::make_unique<Impl>()) {}

OfflinePunctuationWrapper::~OfflinePunctuationWrapper() = default;

PunctuationInitializeResult OfflinePunctuationWrapper::initialize(
    const PunctuationOfflineEngineConfig& config) {
  return pImpl->initialize(config);
}

PunctuationAddResult OfflinePunctuationWrapper::addPunctuation(
    const std::string& text) {
  return pImpl->addPunctuation(text);
}

const std::string& OfflinePunctuationWrapper::executionProvider() const {
  return pImpl->executionProvider_;
}

bool OfflinePunctuationWrapper::isInitialized() const {
  return pImpl->isInitialized();
}

void OfflinePunctuationWrapper::release() { pImpl->release(); }

// --- Online ---

class OnlinePunctuationWrapper::Impl {
 public:
  ~Impl() { sherpaonnx::SoReleaseNoThrow([this] { release(); }); }

  PunctuationInitializeResult initialize(const PunctuationOnlineEngineConfig& engineConfig) {
    release();
    PunctuationInitializeResult out;
    std::string invalid;
    if (!PunctuationOnlineEngineConfigInvariants(engineConfig, &invalid)) {
      out.error = invalid;
      PUNCT_LOGE("online init fail: %s", out.error.c_str());
      return out;
    }

    cnnPath_ = engineConfig.cnnBilstmPath;
    bpePath_ = engineConfig.bpeVocabPath;
    provider_ = engineConfig.provider;
    requestedProvider_ = provider_;

    SherpaOnnxOnlinePunctuationConfig config;
    std::memset(&config, 0, sizeof(config));
    config.model.cnn_bilstm = cnnPath_.c_str();
    config.model.bpe_vocab = bpePath_.c_str();
    config.model.num_threads = engineConfig.numThreads;
    config.model.debug = engineConfig.debug ? 1 : 0;

    auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider_, "online punctuation",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
          config.model.provider = step.engine_provider.c_str();
          if (!GuardNativeRunRethrowOom("SherpaOnnxCreateOnlinePunctuation", error, [&] {
                SHERPAONNX_INJECT_OOM("punctuation", kInit);
                handle_ = SherpaOnnxCreateOnlinePunctuation(&config);
              })) {
            handle_ = nullptr;
            return false;
          }
          if (handle_ == nullptr) {
            *error = sherpaonnx::NativeCreateNullMessage("SherpaOnnxCreateOnlinePunctuation");
            return false;
          }
          return true;
        },
            sherpa_onnx::EngineKind::kSherpa);
    out.providerReport = ladder.ReportJson();
    if (!ladder.ok) {
      out.error = ladder.error;
      out.outOfMemory = ladder.out_of_memory;
      out.providerFailed = ladder.provider_failed;
      PUNCT_LOGE("online init fail: %s", out.error.c_str());
      return out;
    }
    out.providerAttempts = std::move(ladder.attempts);
    executionProvider_ = ladder.execution_provider;
    out.executionProvider = executionProvider_;

    out.success = true;
    PUNCT_LOGI("online init ok model=%s bpe=%s", cnnPath_.c_str(),
               bpePath_.c_str());
    return out;
  }

  PunctuationAddResult addPunctuation(const std::string& text, bool closeFinalSentence) {
    PunctuationAddResult out;
    if (handle_ == nullptr) {
      out.error = "Online punctuation not initialized";
      return out;
    }
    const char* result = nullptr;
    (void)sherpa_onnx::TakeAllocationFailure();
    if (!GuardNativeRunResult("SherpaOnnxOnlinePunctuationAddPunct", &out, [&] {
          SHERPAONNX_INJECT_OOM("punctuation", kRun);
          result = SherpaOnnxOnlinePunctuationAddPunct(handle_, text.c_str());
        })) {
      PUNCT_LOGE("online addPunct fail: %s", out.error.c_str());
      if (!out.outOfMemory) {
        out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
      }
      if (!out.errorCode.empty()) {
        out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
      }
      return out;
    }
    if (result == nullptr) {
      // sherpa-onnx catches the run's exception and returns null: an allocation that
      // failed through operator new is out of memory, anything else a failed run.
      if (sherpa_onnx::TakeAllocationFailure()) {
        out.outOfMemory = true;
        out.error = "SherpaOnnxOnlinePunctuationAddPunct failed: out of memory";
      } else {
        out.error = sherpaonnx::NativeRunNullMessage("SherpaOnnxOnlinePunctuationAddPunct");
        out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
        if (!out.errorCode.empty()) {
          out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
        }
      }
      PUNCT_LOGE("online addPunct fail: %s", out.error.c_str());
      return out;
    }
    out.text = punct_text::RestoreInputWordBreaks(text, result);
    SherpaOnnxOnlinePunctuationFreeText(result);
    if (closeFinalSentence) out.text = punct_text::CloseFinalSentence(out.text);
    out.success = true;
    return out;
  }

  bool isInitialized() const { return handle_ != nullptr; }

  void release() {
    if (handle_ != nullptr) {
      SherpaOnnxDestroyOnlinePunctuation(handle_);
      handle_ = nullptr;
      PUNCT_LOGI("online released");
    }
  }

 private:
  const SherpaOnnxOnlinePunctuation* handle_ = nullptr;
  std::string cnnPath_;
  std::string bpePath_;
  std::string provider_;

 public:
  std::string requestedProvider_;
  std::string executionProvider_ = "cpu";
};

OnlinePunctuationWrapper::OnlinePunctuationWrapper()
    : pImpl(std::make_unique<Impl>()) {}

OnlinePunctuationWrapper::~OnlinePunctuationWrapper() = default;

PunctuationInitializeResult OnlinePunctuationWrapper::initialize(
    const PunctuationOnlineEngineConfig& config) {
  return pImpl->initialize(config);
}

PunctuationAddResult OnlinePunctuationWrapper::addPunctuation(
    const std::string& text, bool closeFinalSentence) {
  return pImpl->addPunctuation(text, closeFinalSentence);
}

const std::string& OnlinePunctuationWrapper::executionProvider() const {
  return pImpl->executionProvider_;
}

bool OnlinePunctuationWrapper::isInitialized() const {
  return pImpl->isInitialized();
}

void OnlinePunctuationWrapper::release() { pImpl->release(); }

}  // namespace sherpaonnx
