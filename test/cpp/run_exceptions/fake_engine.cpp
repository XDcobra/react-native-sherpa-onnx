#include "fake_engine.h"

#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <mutex>
#include <new>
#include <stdexcept>

#include "sherpa-onnx/c-api/c-api.h"

namespace fake_engine {

State& S() {
  static State s;
  return s;
}

void Reset() { S() = State(); }

int VoiceSampleRc() {
  ++S().voiceSampleCalls;
  if (S().voiceSampleAllocFailure) {
    // Like the engine: the allocation fails (the SDK's new handler notes it), the C API swallows it.
    try {
      std::get_new_handler()();  // what operator new runs on a failed allocation
    } catch (const std::bad_alloc&) {
    }
  }
  return S().voiceSampleRc;
}

std::string StepOf(const char* provider) {
  const std::string p = provider != nullptr ? provider : "";
  if (p.empty()) return "cpu";
  // Plain `coreml` is ONNX Runtime's default format.
  if (p == "coreml") return "coreml/NeuralNetwork";
  if (p.rfind("coreml:", 0) != 0) return p;
  std::ifstream is(p.substr(7));
  std::string line;
  std::string format = "NeuralNetwork";
  while (std::getline(is, line)) {
    if (line.rfind("ModelFormat=", 0) == 0) format = line.substr(12);
  }
  return "coreml/" + format;
}

void ThrowNow(Throw kind) {
  switch (kind) {
    case Throw::kBadAlloc:
      throw std::bad_alloc();
    case Throw::kNonStd:
      throw 42;
    case Throw::kOrtBadAllocText:
      throw std::runtime_error("std::bad_alloc");
    default:
      throw std::runtime_error(kRunMessage);
  }
}

namespace {

// Every handle is a distinct one-byte allocation so ownership mistakes are
// visible to the leak counters (and to ASan, if enabled).
template <class T>
const T* NewHandle() {
  ++S().liveHandles;
  return reinterpret_cast<const T*>(new char[1]);
}

template <class T>
void DeleteHandle(const T* p) {
  if (p == nullptr) return;
  --S().liveHandles;
  delete[] reinterpret_cast<const char*>(p);
}

void MaybeThrowCreate(const char* provider) {
  const std::string step = StepOf(provider);
  S().createdSteps.push_back(step);
  S().currentStep = step;
  if (S().createFailSteps.count(step) != 0) {
    throw std::runtime_error(S().createFailText.empty() ? "fake create failure at " + step
                                                        : S().createFailText);
  }
  if (S().create != Throw::kNone) ThrowNow(S().create);
}

// Creates that take no provider (the embedding manager).
void MaybeThrowCreate() {
  if (S().create != Throw::kNone) ThrowNow(S().create);
}

void MaybeThrowRun() {
  if (S().runFailSteps.count(S().currentStep) != 0) ThrowNow(Throw::kRuntimeError);
  if (S().run != Throw::kNone) ThrowNow(S().run);
}

char* DupString(const char* s) {
  ++S().liveResults;
  char* out = static_cast<char*>(std::malloc(std::strlen(s) + 1));
  std::strcpy(out, s);
  return out;
}

const SherpaOnnxDenoisedAudio* NewDenoised(int32_t n, int32_t sr) {
  ++S().liveResults;
  auto* a = new SherpaOnnxDenoisedAudio;
  auto* samples = new float[n > 0 ? n : 1]();
  a->samples = samples;
  a->n = n;
  a->sample_rate = sr;
  return a;
}

}  // namespace
}  // namespace fake_engine

using fake_engine::DeleteHandle;
using fake_engine::NewHandle;

extern "C" {

// ---- offline / online punctuation -----------------------------------------
const SherpaOnnxOfflinePunctuation* SherpaOnnxCreateOfflinePunctuation(
    const SherpaOnnxOfflinePunctuationConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxOfflinePunctuation>();
}
void SherpaOnnxDestroyOfflinePunctuation(const SherpaOnnxOfflinePunctuation* p) {
  DeleteHandle(p);
}
const char* SherpaOfflinePunctuationAddPunct(const SherpaOnnxOfflinePunctuation*,
                                             const char* text) {
  fake_engine::MaybeThrowRun();
  return fake_engine::DupString(text);
}
void SherpaOfflinePunctuationFreeText(const char* text) {
  --fake_engine::S().liveResults;
  std::free(const_cast<char*>(text));
}
const SherpaOnnxOnlinePunctuation* SherpaOnnxCreateOnlinePunctuation(
    const SherpaOnnxOnlinePunctuationConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxOnlinePunctuation>();
}
void SherpaOnnxDestroyOnlinePunctuation(const SherpaOnnxOnlinePunctuation* p) {
  DeleteHandle(p);
}
const char* SherpaOnnxOnlinePunctuationAddPunct(const SherpaOnnxOnlinePunctuation*,
                                                const char* text) {
  fake_engine::MaybeThrowRun();
  return fake_engine::DupString(text);
}
void SherpaOnnxOnlinePunctuationFreeText(const char* text) {
  --fake_engine::S().liveResults;
  std::free(const_cast<char*>(text));
}

// ---- offline / online speech enhancement ----------------------------------
const SherpaOnnxOfflineSpeechDenoiser* SherpaOnnxCreateOfflineSpeechDenoiser(
    const SherpaOnnxOfflineSpeechDenoiserConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxOfflineSpeechDenoiser>();
}
void SherpaOnnxDestroyOfflineSpeechDenoiser(const SherpaOnnxOfflineSpeechDenoiser* p) {
  DeleteHandle(p);
}
int32_t SherpaOnnxOfflineSpeechDenoiserGetSampleRate(const SherpaOnnxOfflineSpeechDenoiser*) {
  return 16000;
}
const SherpaOnnxDenoisedAudio* SherpaOnnxOfflineSpeechDenoiserRun(
    const SherpaOnnxOfflineSpeechDenoiser*, const float*, int32_t n, int32_t sr) {
  fake_engine::MaybeThrowRun();
  return fake_engine::NewDenoised(n, sr);
}
int32_t SherpaOnnxOfflineSpeechDenoiserSetVoiceSample(
    const SherpaOnnxOfflineSpeechDenoiser*, const float*, int32_t, int32_t) {
  fake_engine::MaybeThrowRun();
  return fake_engine::VoiceSampleRc();
}
const SherpaOnnxOnlineSpeechDenoiser* SherpaOnnxCreateOnlineSpeechDenoiser(
    const SherpaOnnxOnlineSpeechDenoiserConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxOnlineSpeechDenoiser>();
}
void SherpaOnnxDestroyOnlineSpeechDenoiser(const SherpaOnnxOnlineSpeechDenoiser* p) {
  DeleteHandle(p);
}
int32_t SherpaOnnxOnlineSpeechDenoiserGetSampleRate(const SherpaOnnxOnlineSpeechDenoiser*) {
  return 16000;
}
int32_t SherpaOnnxOnlineSpeechDenoiserGetFrameShiftInSamples(
    const SherpaOnnxOnlineSpeechDenoiser*) {
  return 160;
}
const SherpaOnnxDenoisedAudio* SherpaOnnxOnlineSpeechDenoiserRun(
    const SherpaOnnxOnlineSpeechDenoiser*, const float*, int32_t n, int32_t sr) {
  fake_engine::MaybeThrowRun();
  return fake_engine::NewDenoised(n, sr);
}
const SherpaOnnxDenoisedAudio* SherpaOnnxOnlineSpeechDenoiserFlush(
    const SherpaOnnxOnlineSpeechDenoiser*) {
  fake_engine::MaybeThrowRun();
  return fake_engine::NewDenoised(4, 16000);
}
void SherpaOnnxOnlineSpeechDenoiserReset(const SherpaOnnxOnlineSpeechDenoiser*) {
  fake_engine::MaybeThrowRun();
}
int32_t SherpaOnnxOnlineSpeechDenoiserSetVoiceSample(
    const SherpaOnnxOnlineSpeechDenoiser*, const float*, int32_t, int32_t) {
  fake_engine::MaybeThrowRun();
  return fake_engine::VoiceSampleRc();
}
void SherpaOnnxDestroyDenoisedAudio(const SherpaOnnxDenoisedAudio* p) {
  if (p == nullptr) return;
  --fake_engine::S().liveResults;
  delete[] p->samples;
  delete p;
}

// ---- offline stream shared by audio tagging and language identification ----
void SherpaOnnxAcceptWaveformOffline(const SherpaOnnxOfflineStream*, int32_t,
                                     const float*, int32_t) {
  fake_engine::MaybeThrowRun();
}
void SherpaOnnxDestroyOfflineStream(const SherpaOnnxOfflineStream* p) {
  if (p == nullptr) return;
  --fake_engine::S().liveStreams;
  delete[] reinterpret_cast<const char*>(p);
}

// ---- audio tagging --------------------------------------------------------
const SherpaOnnxAudioTagging* SherpaOnnxCreateAudioTagging(
    const SherpaOnnxAudioTaggingConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxAudioTagging>();
}
void SherpaOnnxDestroyAudioTagging(const SherpaOnnxAudioTagging* p) { DeleteHandle(p); }
const SherpaOnnxOfflineStream* SherpaOnnxAudioTaggingCreateOfflineStream(
    const SherpaOnnxAudioTagging*) {
  ++fake_engine::S().liveStreams;
  return reinterpret_cast<const SherpaOnnxOfflineStream*>(new char[1]);
}
const SherpaOnnxAudioEvent* const* SherpaOnnxAudioTaggingCompute(
    const SherpaOnnxAudioTagging*, const SherpaOnnxOfflineStream*, int32_t) {
  fake_engine::MaybeThrowRun();
  ++fake_engine::S().liveResults;
  auto** list = new const SherpaOnnxAudioEvent*[2];
  auto* ev = new SherpaOnnxAudioEvent;
  ev->name = "Speech";
  ev->index = 0;
  ev->prob = 0.9f;
  list[0] = ev;
  list[1] = nullptr;
  return list;
}
void SherpaOnnxAudioTaggingFreeResults(const SherpaOnnxAudioEvent* const* r) {
  if (r == nullptr) return;
  --fake_engine::S().liveResults;
  delete r[0];
  delete[] r;
}

// ---- spoken language identification ---------------------------------------
const SherpaOnnxSpokenLanguageIdentification* SherpaOnnxCreateSpokenLanguageIdentification(
    const SherpaOnnxSpokenLanguageIdentificationConfig* c) {
  fake_engine::MaybeThrowCreate(c->provider);
  return NewHandle<SherpaOnnxSpokenLanguageIdentification>();
}
void SherpaOnnxDestroySpokenLanguageIdentification(
    const SherpaOnnxSpokenLanguageIdentification* p) {
  DeleteHandle(p);
}
SherpaOnnxOfflineStream* SherpaOnnxSpokenLanguageIdentificationCreateOfflineStream(
    const SherpaOnnxSpokenLanguageIdentification*) {
  ++fake_engine::S().liveStreams;
  return reinterpret_cast<SherpaOnnxOfflineStream*>(new char[1]);
}
const SherpaOnnxSpokenLanguageIdentificationResult*
SherpaOnnxSpokenLanguageIdentificationCompute(
    const SherpaOnnxSpokenLanguageIdentification*, const SherpaOnnxOfflineStream*) {
  fake_engine::MaybeThrowRun();
  ++fake_engine::S().liveResults;
  auto* r = new SherpaOnnxSpokenLanguageIdentificationResult;
  r->lang = "en";
  return r;
}
void SherpaOnnxDestroySpokenLanguageIdentificationResult(
    const SherpaOnnxSpokenLanguageIdentificationResult* r) {
  if (r == nullptr) return;
  --fake_engine::S().liveResults;
  delete r;
}

// ---- keyword spotting ------------------------------------------------------
const SherpaOnnxKeywordSpotter* SherpaOnnxCreateKeywordSpotter(
    const SherpaOnnxKeywordSpotterConfig* c) {
  fake_engine::MaybeThrowCreate(c->model_config.provider);
  return NewHandle<SherpaOnnxKeywordSpotter>();
}
void SherpaOnnxDestroyKeywordSpotter(const SherpaOnnxKeywordSpotter* p) { DeleteHandle(p); }
const SherpaOnnxOnlineStream* SherpaOnnxCreateKeywordStream(const SherpaOnnxKeywordSpotter*) {
  fake_engine::MaybeThrowRun();
  ++fake_engine::S().liveStreams;
  return reinterpret_cast<const SherpaOnnxOnlineStream*>(new char[1]);
}
const SherpaOnnxOnlineStream* SherpaOnnxCreateKeywordStreamWithKeywords(
    const SherpaOnnxKeywordSpotter*, const char*) {
  fake_engine::MaybeThrowRun();
  ++fake_engine::S().liveStreams;
  return reinterpret_cast<const SherpaOnnxOnlineStream*>(new char[1]);
}
void SherpaOnnxDestroyOnlineStream(const SherpaOnnxOnlineStream* p) {
  if (p == nullptr) return;
  --fake_engine::S().liveStreams;
  delete[] reinterpret_cast<const char*>(p);
}
void SherpaOnnxOnlineStreamAcceptWaveform(const SherpaOnnxOnlineStream*, int32_t,
                                          const float*, int32_t) {
  fake_engine::MaybeThrowRun();
}
void SherpaOnnxOnlineStreamInputFinished(const SherpaOnnxOnlineStream*) {
  fake_engine::MaybeThrowRun();
}
int32_t SherpaOnnxIsKeywordStreamReady(const SherpaOnnxKeywordSpotter*,
                                       const SherpaOnnxOnlineStream*) {
  fake_engine::MaybeThrowRun();
  return 0;
}
void SherpaOnnxDecodeKeywordStream(const SherpaOnnxKeywordSpotter*,
                                   const SherpaOnnxOnlineStream*) {
  fake_engine::MaybeThrowRun();
}
const SherpaOnnxKeywordResult* SherpaOnnxGetKeywordResult(
    const SherpaOnnxKeywordSpotter*, const SherpaOnnxOnlineStream*) {
  fake_engine::MaybeThrowRun();
  return nullptr;
}
void SherpaOnnxDestroyKeywordResult(const SherpaOnnxKeywordResult*) {}
void SherpaOnnxResetKeywordStream(const SherpaOnnxKeywordSpotter*,
                                  const SherpaOnnxOnlineStream*) {}

// ---- voice activity detection ---------------------------------------------
const SherpaOnnxVoiceActivityDetector* SherpaOnnxCreateVoiceActivityDetector(
    const SherpaOnnxVadModelConfig* c, float) {
  fake_engine::MaybeThrowCreate(c->provider);
  return NewHandle<SherpaOnnxVoiceActivityDetector>();
}
void SherpaOnnxDestroyVoiceActivityDetector(const SherpaOnnxVoiceActivityDetector* p) {
  DeleteHandle(p);
}
void SherpaOnnxVoiceActivityDetectorAcceptWaveform(const SherpaOnnxVoiceActivityDetector*,
                                                   const float*, int32_t) {
  fake_engine::MaybeThrowRun();
}
void SherpaOnnxVoiceActivityDetectorFlush(const SherpaOnnxVoiceActivityDetector*) {
  fake_engine::MaybeThrowRun();
}
void SherpaOnnxVoiceActivityDetectorReset(const SherpaOnnxVoiceActivityDetector*) {}
void SherpaOnnxVoiceActivityDetectorClear(const SherpaOnnxVoiceActivityDetector*) {}
int32_t SherpaOnnxVoiceActivityDetectorDetected(const SherpaOnnxVoiceActivityDetector*) {
  return 0;
}
int32_t SherpaOnnxVoiceActivityDetectorEmpty(const SherpaOnnxVoiceActivityDetector*) {
  return 1;
}
const SherpaOnnxSpeechSegment* SherpaOnnxVoiceActivityDetectorFront(
    const SherpaOnnxVoiceActivityDetector*) {
  return nullptr;
}
void SherpaOnnxVoiceActivityDetectorPop(const SherpaOnnxVoiceActivityDetector*) {}
void SherpaOnnxDestroySpeechSegment(const SherpaOnnxSpeechSegment*) {}

// ---- speaker embedding extractor (shared by SID and diarization) ------------
const SherpaOnnxSpeakerEmbeddingExtractor* SherpaOnnxCreateSpeakerEmbeddingExtractor(
    const SherpaOnnxSpeakerEmbeddingExtractorConfig* c) {
  // The hook may block. Serialize only the fake engine's counters and step list.
  const auto& hook = fake_engine::S().beforeEmbeddingCreate;
  if (hook) hook(c->model);
  static std::mutex createMutex;
  std::lock_guard<std::mutex> lock(createMutex);
  fake_engine::MaybeThrowCreate(c->provider);
  return NewHandle<SherpaOnnxSpeakerEmbeddingExtractor>();
}
void SherpaOnnxDestroySpeakerEmbeddingExtractor(const SherpaOnnxSpeakerEmbeddingExtractor* p) {
  DeleteHandle(p);
}
int32_t SherpaOnnxSpeakerEmbeddingExtractorDim(const SherpaOnnxSpeakerEmbeddingExtractor*) {
  return 4;
}
const SherpaOnnxOnlineStream* SherpaOnnxSpeakerEmbeddingExtractorCreateStream(
    const SherpaOnnxSpeakerEmbeddingExtractor*) {
  ++fake_engine::S().liveStreams;
  return reinterpret_cast<const SherpaOnnxOnlineStream*>(new char[1]);
}
int32_t SherpaOnnxSpeakerEmbeddingExtractorIsReady(const SherpaOnnxSpeakerEmbeddingExtractor*,
                                                   const SherpaOnnxOnlineStream*) {
  return 1;
}
const float* SherpaOnnxSpeakerEmbeddingExtractorComputeEmbedding(
    const SherpaOnnxSpeakerEmbeddingExtractor*, const SherpaOnnxOnlineStream*) {
  fake_engine::MaybeThrowRun();
  ++fake_engine::S().liveResults;
  return new float[4]{0.5f, 0.5f, 0.5f, 0.5f};
}
void SherpaOnnxSpeakerEmbeddingExtractorDestroyEmbedding(const float* v) {
  if (v == nullptr) return;
  --fake_engine::S().liveResults;
  delete[] v;
}

// ---- speaker embedding manager ---------------------------------------------
const SherpaOnnxSpeakerEmbeddingManager* SherpaOnnxCreateSpeakerEmbeddingManager(int32_t) {
  fake_engine::MaybeThrowCreate();
  return NewHandle<SherpaOnnxSpeakerEmbeddingManager>();
}
void SherpaOnnxDestroySpeakerEmbeddingManager(const SherpaOnnxSpeakerEmbeddingManager* p) {
  DeleteHandle(p);
}
int32_t SherpaOnnxSpeakerEmbeddingManagerAdd(const SherpaOnnxSpeakerEmbeddingManager*,
                                             const char*, const float*) {
  fake_engine::MaybeThrowRun();
  return 1;
}
int32_t SherpaOnnxSpeakerEmbeddingManagerAddListFlattened(
    const SherpaOnnxSpeakerEmbeddingManager*, const char*, const float*, int32_t) {
  fake_engine::MaybeThrowRun();
  return 1;
}
int32_t SherpaOnnxSpeakerEmbeddingManagerContains(const SherpaOnnxSpeakerEmbeddingManager*,
                                                  const char*) {
  return 0;
}
void SherpaOnnxSpeakerEmbeddingManagerDestroyEmbedding(const float*) {}
void SherpaOnnxSpeakerEmbeddingManagerFreeAllSpeakers(const char* const*) {}
const char* const* SherpaOnnxSpeakerEmbeddingManagerGetAllSpeakers(
    const SherpaOnnxSpeakerEmbeddingManager*) {
  return nullptr;
}
const float* SherpaOnnxSpeakerEmbeddingManagerGetEmbedding(
    const SherpaOnnxSpeakerEmbeddingManager*, const char*) {
  return nullptr;
}
int32_t SherpaOnnxSpeakerEmbeddingManagerNumSpeakers(const SherpaOnnxSpeakerEmbeddingManager*) {
  return 0;
}
int32_t SherpaOnnxSpeakerEmbeddingManagerRemove(const SherpaOnnxSpeakerEmbeddingManager*,
                                                const char*) {
  return 0;
}
const char* SherpaOnnxSpeakerEmbeddingManagerSearch(const SherpaOnnxSpeakerEmbeddingManager*,
                                                    const float*, float) {
  return nullptr;
}
void SherpaOnnxSpeakerEmbeddingManagerFreeSearch(const char*) {}
int32_t SherpaOnnxSpeakerEmbeddingManagerVerify(const SherpaOnnxSpeakerEmbeddingManager*,
                                                const char*, const float*, float) {
  return 0;
}

// ---- offline source separation ---------------------------------------------
const SherpaOnnxOfflineSourceSeparation* SherpaOnnxCreateOfflineSourceSeparation(
    const SherpaOnnxOfflineSourceSeparationConfig* c) {
  fake_engine::MaybeThrowCreate(c->model.provider);
  return NewHandle<SherpaOnnxOfflineSourceSeparation>();
}
void SherpaOnnxDestroyOfflineSourceSeparation(const SherpaOnnxOfflineSourceSeparation* p) {
  DeleteHandle(p);
}
int32_t SherpaOnnxOfflineSourceSeparationGetNumberOfStems(
    const SherpaOnnxOfflineSourceSeparation*) {
  return 2;
}
int32_t SherpaOnnxOfflineSourceSeparationGetOutputSampleRate(
    const SherpaOnnxOfflineSourceSeparation*) {
  return 44100;
}
const SherpaOnnxSourceSeparationOutput* SherpaOnnxOfflineSourceSeparationProcessWithCallback(
    const SherpaOnnxOfflineSourceSeparation*, const float* const*, int32_t, int32_t num_samples,
    int32_t sample_rate, SherpaOnnxOfflineSourceSeparationProgressCallback callback, void* arg) {
  fake_engine::MaybeThrowRun();
  // Two chunks, like upstream: the callback runs inside the engine call.
  if (callback != nullptr) {
    callback(1, 2, arg);
    callback(2, 2, arg);
  }
  ++fake_engine::S().liveResults;
  auto* stems = new SherpaOnnxSourceSeparationStem[2];
  for (int i = 0; i < 2; ++i) {
    stems[i].num_channels = 2;
    stems[i].n = num_samples;
    stems[i].samples = new float*[2];
    for (int c = 0; c < 2; ++c) stems[i].samples[c] = new float[num_samples]();
  }
  auto* out = new SherpaOnnxSourceSeparationOutput;
  out->stems = stems;
  out->num_stems = 2;
  out->sample_rate = sample_rate;
  return out;
}
void SherpaOnnxDestroySourceSeparationOutput(const SherpaOnnxSourceSeparationOutput* p) {
  if (p == nullptr) return;
  --fake_engine::S().liveResults;
  for (int i = 0; i < p->num_stems; ++i) {
    for (int c = 0; c < p->stems[i].num_channels; ++c) delete[] p->stems[i].samples[c];
    delete[] p->stems[i].samples;
  }
  delete[] p->stems;
  delete p;
}

}  // extern "C"
