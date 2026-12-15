#pragma once

#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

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

inline Samples All() {
  Samples samples;
  for (auto make : {Slid, AudioTagging, Vad, Kws, Punctuation, SpeakerEmbedding, Diarization}) {
    for (auto& sample : make()) samples.push_back(std::move(sample));
  }
  return samples;
}

}  // namespace result_test
