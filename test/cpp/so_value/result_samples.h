#pragma once

#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "audio_tagging/AudioTaggingJsValue.h"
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

inline Samples All() {
  Samples samples;
  for (auto make : {Slid, AudioTagging, Vad, Kws, Punctuation}) {
    for (auto& sample : make()) samples.push_back(std::move(sample));
  }
  return samples;
}

}  // namespace result_test
