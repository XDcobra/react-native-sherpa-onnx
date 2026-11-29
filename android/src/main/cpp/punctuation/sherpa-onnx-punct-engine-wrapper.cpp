#include "sherpa-onnx-punct-engine-wrapper.h"
#include "punct-text-spacing.h"
#include "../ort/NativeRunGuard.h"
#include "../ort/ProviderError.h"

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

// --- Offline ---

class OfflinePunctuationWrapper::Impl {
 public:
  ~Impl() { release(); }

  PunctuationInitializeResult initialize(const std::string& ctTransformerPath,
                                         int32_t numThreads,
                                         const std::string& provider,
                                         bool debug) {
    release();
    PunctuationInitializeResult out;
    if (ctTransformerPath.empty()) {
      out.error = "ct_transformer path is required";
      PUNCT_LOGE("offline init fail: %s", out.error.c_str());
      return out;
    }

    ctPath_ = ctTransformerPath;
    provider_ = provider.empty() ? "cpu" : provider;
    requestedProvider_ = provider_;

    SherpaOnnxOfflinePunctuationConfig config;
    std::memset(&config, 0, sizeof(config));
    config.model.ct_transformer = ctPath_.c_str();
    config.model.num_threads = numThreads > 0 ? numThreads : 1;
    config.model.debug = debug ? 1 : 0;

    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider_, {ctPath_}, "offline punctuation",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
          config.model.provider = step.engine_provider.c_str();
          if (!GuardNativeRun("SherpaOnnxCreateOfflinePunctuation", error, [&] { handle_ = SherpaOnnxCreateOfflinePunctuation(&config); })) {
            handle_ = nullptr;
            return false;
          }
          if (handle_ == nullptr) {
            *error = "SherpaOnnxCreateOfflinePunctuation returned null";
            return false;
          }
          return true;
        },
        [&](std::string* error) {
          const char* r = nullptr;
          if (!GuardNativeRun("SherpaOfflinePunctuationAddPunct", error, [&] {
                r = SherpaOfflinePunctuationAddPunct(handle_, "hello how are you");
              })) {
            return false;
          }
          if (r == nullptr) {
            *error = "SherpaOfflinePunctuationAddPunct returned null";
            return false;
          }
          SherpaOfflinePunctuationFreeText(r);
          return true;
        },
        [&]() {
          SherpaOnnxDestroyOfflinePunctuation(handle_);
          handle_ = nullptr;
        });
    if (!ladder.ok) {
      out.error = ladder.error;
      PUNCT_LOGE("offline init fail: %s", out.error.c_str());
      return out;
    }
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
    if (!GuardNativeRun("SherpaOfflinePunctuationAddPunct", &out.error, [&] {
          result = SherpaOfflinePunctuationAddPunct(handle_, text.c_str());
        })) {
      PUNCT_LOGE("offline addPunct fail: %s", out.error.c_str());
      out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
      if (!out.errorCode.empty()) {
        out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
      }
      return out;
    }
    if (result == nullptr) {
      out.error = "SherpaOfflinePunctuationAddPunct returned null";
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
    const std::string& ctTransformerPath, int32_t numThreads,
    const std::string& provider, bool debug) {
  return pImpl->initialize(ctTransformerPath, numThreads, provider, debug);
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
  ~Impl() { release(); }

  PunctuationInitializeResult initialize(const std::string& cnnBilstmPath,
                                         const std::string& bpeVocabPath,
                                         int32_t numThreads,
                                         const std::string& provider,
                                         bool debug) {
    release();
    PunctuationInitializeResult out;
    if (cnnBilstmPath.empty() || bpeVocabPath.empty()) {
      out.error = "cnn_bilstm and bpe_vocab paths are required";
      PUNCT_LOGE("online init fail: %s", out.error.c_str());
      return out;
    }

    cnnPath_ = cnnBilstmPath;
    bpePath_ = bpeVocabPath;
    provider_ = provider.empty() ? "cpu" : provider;
    requestedProvider_ = provider_;

    SherpaOnnxOnlinePunctuationConfig config;
    std::memset(&config, 0, sizeof(config));
    config.model.cnn_bilstm = cnnPath_.c_str();
    config.model.bpe_vocab = bpePath_.c_str();
    config.model.num_threads = numThreads > 0 ? numThreads : 1;
    config.model.debug = debug ? 1 : 0;

    const auto ladder = sherpa_onnx::RunProviderLadder(
        requestedProvider_, {cnnPath_}, "online punctuation",
        [&](const sherpa_onnx::ProviderStep& step, std::string* error) {
          config.model.provider = step.engine_provider.c_str();
          if (!GuardNativeRun("SherpaOnnxCreateOnlinePunctuation", error, [&] { handle_ = SherpaOnnxCreateOnlinePunctuation(&config); })) {
            handle_ = nullptr;
            return false;
          }
          if (handle_ == nullptr) {
            *error = "SherpaOnnxCreateOnlinePunctuation returned null";
            return false;
          }
          return true;
        },
        [&](std::string* error) {
          const char* r = nullptr;
          if (!GuardNativeRun("SherpaOnnxOnlinePunctuationAddPunct", error, [&] {
                r = SherpaOnnxOnlinePunctuationAddPunct(handle_, "hello how are you");
              })) {
            return false;
          }
          if (r == nullptr) {
            *error = "SherpaOnnxOnlinePunctuationAddPunct returned null";
            return false;
          }
          SherpaOnnxOnlinePunctuationFreeText(r);
          return true;
        },
        [&]() {
          SherpaOnnxDestroyOnlinePunctuation(handle_);
          handle_ = nullptr;
        });
    if (!ladder.ok) {
      out.error = ladder.error;
      PUNCT_LOGE("online init fail: %s", out.error.c_str());
      return out;
    }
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
    if (!GuardNativeRun("SherpaOnnxOnlinePunctuationAddPunct", &out.error, [&] {
          result = SherpaOnnxOnlinePunctuationAddPunct(handle_, text.c_str());
        })) {
      PUNCT_LOGE("online addPunct fail: %s", out.error.c_str());
      out.errorCode = sherpa_onnx::ProviderFailedCode("PUNCTUATION", executionProvider_);
      if (!out.errorCode.empty()) {
        out.error = sherpa_onnx::ProviderFailedMessage(out.error, executionProvider_);
      }
      return out;
    }
    if (result == nullptr) {
      out.error = "SherpaOnnxOnlinePunctuationAddPunct returned null";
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
    const std::string& cnnBilstmPath, const std::string& bpeVocabPath,
    int32_t numThreads, const std::string& provider, bool debug) {
  return pImpl->initialize(cnnBilstmPath, bpeVocabPath, numThreads, provider,
                           debug);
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
