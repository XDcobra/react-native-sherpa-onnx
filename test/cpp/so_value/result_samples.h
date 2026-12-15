#pragma once

#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <type_traits>

#include "kws/sherpa-onnx-kws-engine-wrapper.h"
#include "stt/sherpa-onnx-online-stt-engine-wrapper.h"
#include <vector>

#include "common/DetectResultValue.h"
#include "document/DocStructureJsValue.h"
#include "alignment/AlignmentJsValue.h"
#include "enhancement/EnhancementJsValue.h"
#include "separation/SeparationJsValue.h"
#include "stt/SttInitJsValue.h"
#include "stt/SttResultJsValue.h"
#include "tts/TtsResultJsValue.h"
#include "tts/TtsInitJsValue.h"
#include "audio_tagging/AudioTaggingJsValue.h"
#include "diarization/DiarizationJsValue.h"
#include "speaker-embedding/SpeakerEmbeddingJsValue.h"
#include "kws/KwsJsValue.h"
#include "punctuation/PunctuationJsValue.h"
#include "slid/SlidJsValue.h"
#include "vad/VadJsValue.h"
#include "so_value_snapshot.h"

namespace result_test {

using Samples = std::vector<std::pair<std::string, so::Value>>;

inline std::map<std::string, std::string> Goldens() {
  std::ifstream file(RESULT_GOLDEN_FILE);
  std::map<std::string, std::string> out;
  std::string line;
  while (std::getline(file, line)) {
    if (line.empty() || line[0] == '#') continue;
    auto space = line.find(' ');
    out.emplace(line.substr(0, space), line.substr(space + 1));
  }
  return out;
}

inline Samples Slid() {
  using namespace sherpaonnx;
  SlidInitializeResult load;
  load.providerAttempts.push_back({"cpu", "", "created", "", "", 3});
  return {
      {"slid_init", BuildSlidInitJsValue(load)},
      {"slid_identify", BuildSlidIdentifyJsValue("en", 500000, 2.5)},
      {"slid_empty", BuildSlidIdentifyJsValue("", 0, 0)},
      {"slid_no_speech", BuildSlidLabelsJsValue({}, 16000)},
      {"slid_labels", BuildSlidLabelsJsValue({{0, 8000, 750000, "en"}, {8000, 12000, 0, ""},
                                              {12000, 16000, 0, "fr"}}, 16000)},
  };
}

inline Samples AudioTagging() {
  using namespace sherpaonnx;
  return {
      {"tag_empty", BuildAudioTaggingJsValue({}, 5, 0, 0)},
      {"tag_compute", BuildAudioTaggingJsValue({{"Speech", 3, 0.75f}, {"", 0, 0.125f}}, 2, 500000, 2.5)},
  };
}

inline Samples Vad() {
  using namespace sherpaonnx;
  VadEngineInitializeResult load;
  load.executionProvider.clear();
  return {
      {"vad_init", BuildVadInitJsValue(load)},
      {"vad_empty", BuildVadRunJsValue(1, 16, 0, 0)},
      {"vad_run", BuildVadRunJsValue(4, 2000, 2, 75000)},
      {"vad_pop", BuildVadSegmentsJsValue({{4294967296LL, 4294968496LL, 75000}})},
  };
}

inline Samples Kws() {
  using namespace sherpaonnx;
  return {
      {"kws_empty", BuildKwsResultJsValue({})},
      {"kws_hit", BuildKwsResultJsValue({"hello", {"he", "llo"}, {0, 4294967300LL}, 4294967296LL})},
  };
}

inline Samples Punctuation() {
  using namespace sherpaonnx;
  PunctuationInitializeResult load;
  load.providerAttempts = {{"coreml", "", "unavailable", "platform", "unsupported", 2},
                           {"cpu", "", "created", "", "", 3}};
  return {
      {"punct_offline", BuildPunctuationInitJsValue({}, "ct_transformer", {})},
      {"punct_online", BuildPunctuationInitJsValue(load, "cnn_bilstm", {{"cnn_bilstm", "/models"}})},
  };
}

inline Samples SpeakerEmbedding() {
  using namespace sherpaonnx;
  return {
      {"speaker_compute", BuildSpeakerEmbeddingJsValue(std::vector<float>{0.125f, -0.5f, 1.f})},
      {"speaker_empty", BuildSpeakerEmbeddingJsValue(std::vector<float>{})},
      {"speaker_get", BuildSpeakerEmbeddingJsValue(std::vector<float>{0.25f, -1.f})},
      {"speaker_missing", BuildSpeakerEmbeddingJsValue(std::nullopt)},
      {"speaker_get_empty", BuildSpeakerEmbeddingJsValue(std::vector<float>{})},
      {"speaker_enroll", BuildSpeakerManagerAddJsValue(true, std::vector<float>{0.125f, -0.5f, 0.25f, 1.f})},
      {"speaker_enroll_failed", BuildSpeakerManagerAddJsValue(false, std::vector<float>{0.125f, -0.5f})},
      {"speaker_enroll_empty", BuildSpeakerManagerAddJsValue(false, std::vector<float>{})},
      {"speaker_add", BuildSpeakerManagerAddJsValue(true, std::nullopt)},
  };
}

inline Samples Diarization() {
  using namespace sherpaonnx;
  DiarizationProcessResult result;
  result.success = true;
  result.segments = {{0.25f, 1.5f, 1, -1.f}, {1.5f, 2.f, 0}};
  result.numSpeakers = 2;
  result.sampleRate = 16000;
  result.speakersPerFrame = {0, 2, 1};
  DiarizationProcessResult empty;
  empty.success = true;
  return {
      {"diar_process", BuildDiarizationProcessJsValue(result)},
      {"diar_empty", BuildDiarizationProcessJsValue(empty)},
      {"diar_written", BuildDiarizationProcessJsValue(result, 8000)},
      {"diar_written_empty", BuildDiarizationProcessJsValue(empty, 8000)},
      {"diar_feed", BuildDiarizationFeedJsValue({true, "", "", {{0.25f, 1.5f, 1}, {1.5f, 2.f, 0}}})},
      {"diar_feed_empty", BuildDiarizationFeedJsValue({true, "", "", {}})},
      {"diar_feed_error", BuildDiarizationFeedJsValue({false, "failed", "DIARIZATION_FAILED", {}})},
      {"diar_clusters", BuildDiarizationClusterEmbeddingsJsValue({{2, {0.5f, 0.f, -0.25f}}, {0, {}}})},
      {"diar_clusters_empty", BuildDiarizationClusterEmbeddingsJsValue({})},
  };
}

template <class Result>
void AddDetect(Samples& out, const std::string& name, Result hit, Result miss, const std::string& type) {
  hit.detectedModels = {{type, "/m"}, {"other", ""}};
  hit.quantization = "int8";
  out.emplace_back(name + "_detect", sherpaonnx::BuildDetectResultValue(hit));
  out.emplace_back(name + "_miss", sherpaonnx::BuildDetectResultValue(miss));
}

template <class Result>
void EngineDetect(Samples& out, const std::string& name, Result hit, const std::string& type) {
  using namespace sherpaonnx;
  hit.ok = true;
  hit.detectionSources = {DetectionSource::kFileListing, DetectionSource::kDirName};
  hit.derivedLanguages = {{"en", "en-US"}};
  Result miss;
  miss.error = "missing";
  if constexpr (std::is_same_v<Result, SttDetectResult>) miss.isHardwareSpecificUnsupported = true;
  AddDetect(out, name, hit, miss, type);
}

inline Samples Detect() {
  using namespace sherpaonnx;
  Samples out;
  DiarizationDetectResult diar;
  diar.selectedKind = DiarizationModelKind::kSortformer;
  diar.paths.metadata = "/file";
  diar.isStreaming = true;
  EngineDetect(out, "diar", diar, "sortformer");

  SeparationDetectResult sep;
  sep.selectedKind = SeparationModelKind::kUvr;
  sep.paths.model = "/file";
  EngineDetect(out, "sep", sep, "uvr");

  SpeakerEmbeddingDetectResult speaker;
  speaker.selectedKind = SpeakerEmbeddingModelKind::kWespeaker;
  speaker.paths.model = "/file";
  EngineDetect(out, "speaker", speaker, "wespeaker");

  LanguageIdDetectResult slid;
  slid.selectedKind = LanguageIdModelKind::kWhisper;
  slid.paths.encoder = "/file";
  EngineDetect(out, "slid", slid, "whisper");

  AudioTaggingDetectResult tag;
  tag.selectedKind = AudioTaggingModelKind::kCed;
  tag.paths.labels = "/file";
  EngineDetect(out, "tag", tag, "ced");

  VadDetectResult vad;
  vad.selectedKind = VadModelKind::kSileroVad;
  vad.paths.model = "/file";
  vad.isStreaming = true;
  EngineDetect(out, "vad", vad, "silero_vad");

  EnhancementDetectResult enhance;
  enhance.selectedKind = EnhancementModelKind::kGtcrn;
  enhance.paths.model = "/file";
  enhance.isStreaming = true;
  EngineDetect(out, "enhance", enhance, "gtcrn");

  KwsDetectResult kws;
  kws.selectedKind = KwsModelKind::kTransducer;
  kws.paths.keywords = "/file";
  kws.isStreaming = true;
  EngineDetect(out, "kws", kws, "transducer");

  PunctuationDetectResult punct;
  punct.selectedKind = PunctuationModelKind::kCnnBilstm;
  punct.paths.bpe_vocab = "/file";
  punct.isStreaming = true;
  EngineDetect(out, "punct", punct, "cnn_bilstm");

  AlignmentDetectResult align;
  align.selectedKind = AlignmentModelKind::kWav2Vec2;
  align.paths.vocab = "/file";
  EngineDetect(out, "align", align, "wav2vec2");

  SttDetectResult stt;
  stt.selectedKind = SttModelKind::kTransducer;
  stt.paths.qnn.encoder = "/file";
  stt.isStreaming = true;
  EngineDetect(out, "stt", stt, "transducer");

  TtsDetectResult tts;
  tts.selectedKind = TtsModelKind::kVits;
  tts.paths.ttsModel = "/file";
  tts.numSpeakers = 0;
  tts.sizeTier = "tiny";
  tts.lexiconLanguages = {{"/lex", "default"}};
  EngineDetect(out, "tts", tts, "vits");

  sherpa_onnx::ocr::OcrDetectResult ocr, failed;
  ocr.ok = ocr.hasDet = ocr.hasRec = true;
  ocr.family = ocr.modelType = "ppocr";
  ocr.sizeTier = "tiny";
  ocr.paths.rec_dict = "/file";
  ocr.languages = {{"en", "en-US"}};
  ocr.detectionSources = {"fileListing", "dirName"};
  failed.errorCode = "OCR_DETECT_FAILED";
  failed.errorMessage = "missing";
  AddDetect(out, "ocr", ocr, failed, "ppocr");

  UnifiedModelDetectResult unified, miss;
  unified.success = unified.matched = unified.isStreaming = true;
  unified.modelType = "transducer";
  unified.category = "stt";
  unified.paths = {{"encoder", "/file"}, {"decoder", ""}};
  unified.qnn = {{"inputFrames", "30"}, {"empty", ""}};
  unified.languages = {{"en", "en-US"}};
  unified.detectionSources = {"fileListing", "dirName"};
  miss.error = "missing";
  AddDetect(out, "unified", unified, miss, "transducer");
  return out;
}

inline Samples Init() {
  using namespace sherpaonnx;
  DiarizationInitializeResult diar;
  diar.sampleRate = 16000;
  diar.embeddingDim = 192;  // Native only.
  diar.providerAttempts = {{"cpu", "segmentation", "created", "", "", 3},
                           {"cpu", "embedding", "created", "", "", 3}};
  StreamingDiarizationInitResult stream;
  stream.sampleRate = 16000;
  stream.maxSpeakers = 4;
  stream.feedSamples = 320;
  stream.strideSamples = 160;
  stream.latencySeconds = 0.25f;
  SeparationInitializeResult sep;
  sep.sampleRate = 44100;
  sep.numStems = 2;
  sep.modelType = "uvr";
  sep.detectedModels = {{"uvr", "/m"}};
  SpeakerEmbeddingInitializeResult speaker;
  speaker.dim = 192;
  speaker.modelType = "wespeaker";
  AudioTaggingEngineConfig tag;
  tag.modelType = "ced";
  tag.topK = 5;
  EnhancementInitializeResult enhance;
  enhance.modelType = "gtcrn";
  enhance.sampleRate = 16000;
  enhance.frameShiftInSamples = 160;
  AlignmentEngineConfig align;
  align.hasModel = true;
  align.vocabPath = "/v";
  SttInitializeResult stt{};
  stt.modelType = "whisper";
  stt.decodingMethod = "greedy_search";
  stt.detectedModels = {{"whisper", "/m"}};
  TtsEngineConfig config;
  config.detectedModels = {{"vits", "/m"}};
  TtsInitializeResult tts{};
  tts.acceptsText = false;
  Samples samples = {
      {"diar_init", BuildDiarizationInitJsValue(diar)},
      {"diar_stream_init", BuildStreamingDiarizationInitJsValue(stream)},
      {"sep_init", BuildSeparationInitJsValue(sep)},
      {"sep_empty_init", BuildSeparationInitJsValue({})},
      {"speaker_init", BuildSpeakerEmbeddingInitJsValue(speaker)},
      {"speaker_manager_init", BuildSpeakerManagerInitJsValue()},
      {"tag_init", BuildAudioTaggingInitJsValue({}, tag)},
      {"enhance_init", BuildEnhancementInitJsValue(enhance, false)},
      {"enhance_stream_init", BuildEnhancementInitJsValue(enhance, true)},
      {"kws_init", BuildInitSuccessValue(KwsEngineInitResult{})},
      {"align_init", BuildAlignmentInitJsValue({}, align, "a")},
      {"align_empty_init", BuildAlignmentInitJsValue({}, {}, "a")},
      {"stt_init", BuildSttInitJsValue(stt)},
      {"stt_stream_init", BuildInitSuccessValue(OnlineSttInitResult{})},
      {"tts_init", BuildTtsInitJsValue(tts, config, 22050, 0)},
  };
  speaker.modelType.clear();
  enhance.modelType = " \t";
  tag.modelType = "\n";
  stt.modelType = " ";
  stt.decodingMethod.clear();
  stt.detectedModels.clear();
  samples.emplace_back("speaker_empty_init", BuildSpeakerEmbeddingInitJsValue(speaker));
  samples.emplace_back("enhance_blank_init", BuildEnhancementInitJsValue(enhance, false));
  samples.emplace_back("enhance_stream_blank_init", BuildEnhancementInitJsValue(enhance, true));
  samples.emplace_back("tag_blank_init", BuildAudioTaggingInitJsValue({}, tag));
  samples.emplace_back("punct_blank_init", BuildPunctuationInitJsValue({}, "\r", {}));
  samples.emplace_back("stt_blank_init", BuildSttInitJsValue(stt));
  return samples;
}

inline Samples Stt() {
  using namespace sherpaonnx;
  return {
      {"stt_offline", BuildSttRecognitionJsValue(
          {"hi", {"hi", ""}, {16777217, 4294967297LL}, "en", "happy", "speech", {125000, 0}})},
      {"stt_empty", BuildSttRecognitionJsValue({})},
      {"stt_online", BuildOnlineSttResultJsValue({"a b", {"a", " b"}, {0, 16777217}, 0})},
      {"stt_online_empty", BuildOnlineSttResultJsValue({})},
      {"stt_info", BuildOnlineSttInfoJsValue(16000)},
  };
}

inline Samples Tts() {
  using namespace sherpaonnx;
  return {
      {"tts_info", BuildTtsInfoJsValue(22050, 0, true, "vits")},
      {"tts_generated", BuildTtsGeneratedJsValue({{0.5f, 0.f, -0.25f}, 22050, {}, {}})},
      {"tts_empty", BuildTtsGeneratedJsValue({})},
      {"tts_cancelled", BuildTtsGeneratedJsValue({{}, 0, "TTS_CANCELLED", "TTS synthesis was cancelled"})},
  };
}

inline Samples Alignment() {
  using namespace sherpaonnx;
  return {
      {"align_slice", BuildAlignmentResultValue({{{"one", 0, 0.5}, {"two", 0.5, 1}}, "aligned"})},
      {"align_empty", BuildAlignmentResultValue({{}, "aligned"})},
      {"align_ctc", BuildForcedCtcResultValue({{{"word", 1, 3}, {"", 3, 4}}, 1, {0.25, 2}})},
      {"align_ctc_empty", BuildForcedCtcResultValue({})},
      {"align_written", BuildAlignmentWrittenJsValue("seg_off_1", 2)},
      {"align_written_empty", BuildAlignmentWrittenJsValue("seg_off_1", 0)},
      {"align_segment", BuildAlignmentSegmentJsValue("one", "proportional", "word")},
      {"align_vad", BuildVadAlignmentSegmentJsValue("A. B.", "sentence", 3, 3, 2, 1)},
  };
}

inline Samples Structure() {
  TxtStructure st;
  st.format = "pdf";
  st.title = "Title";
  st.creator = "Author";
  st.language = "en";
  st.blocks.resize(1);
  auto& page = st.sections.emplace_back();
  page.kind = "text";
  page.titleSource = "heading";
  page.title = "Chapter";
  page.label = "iv";
  page.blockCount = 1;
  page.utf16End = 6;
  return {{"document_structure", sherpaonnx::BuildStructureSummary(st)}};
}

inline Samples All() {
  Samples samples;
  for (auto make : {Slid, AudioTagging, Vad, Kws, Punctuation, SpeakerEmbedding, Diarization, Detect, Init,
                    Stt, Tts, Alignment, Structure}) {
    for (auto& sample : make()) samples.push_back(std::move(sample));
  }
  return samples;
}

}  // namespace result_test
