#pragma once

/**
 * The fixtures of the live event payload tests, shared by the builder host test and the two
 * converter tests (Android JNI fake env, iOS Foundation), plus the reader of the frozen wire
 * (live_event_payload_goldens.txt, path in LIVE_EVENT_GOLDEN_FILE).
 */

#include <fstream>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "LiveSegmentAppendedJsValue.h"
#include "LiveTextEventsJsValue.h"
#include "SoValue.h"

namespace events_test {

inline SegRecord Record(const std::string& id, const std::string& kind, const std::string& src,
                        int start, int end, int rate, int64_t durationUs) {
  SegRecord rec;
  rec.id = id;
  rec.kind = kind;
  rec.sourceAudioBufferId = src;
  rec.startSample = start;
  rec.endSample = end;
  rec.sampleRate = rate;
  rec.durationUs = durationUs;
  return rec;
}

/** name -> value; the names are the keys of the golden file. */
inline std::vector<std::pair<std::string, so::Value>> EventSamples() {
  using namespace sherpaonnx::events;
  std::vector<std::pair<std::string, so::Value>> out;

  SegRecord confident = Record("seg-1", "speech", "audio-buf-1", 24000, 48000, 16000, 1500000);
  confident.hasConfidence = true;
  confident.confidence = 0.875;
  LiveSegmentAnnotation annotation;
  annotation.present = true;
  annotation.reason = "silence";
  annotation.source = "vad";
  annotation.createdAtMs = 1700000000000;
  out.emplace_back("segment_appended_annotated_confident",
                   BuildLiveSegmentAppendedValue("seg-buf-1", confident, 2, 3, annotation, 99));

  out.emplace_back("segment_appended_manual_default",
                   BuildLiveSegmentAppendedValue(
                       "seg-buf-2", Record("seg-2", "alignment", "", 100, 200, 16000, 0), 0, 1,
                       LiveSegmentAnnotation{}, 1700000000123));

  out.emplace_back("text_segment_appended",
                   BuildLiveTextSegmentAppendedValue("live-1", "stt", 4, 12, 5));
  out.emplace_back("text_partial_replace", BuildLiveTextPartialValue("live-1", "replace", 5, 7));
  out.emplace_back("text_partial_append_unicode_id",
                   BuildLiveTextPartialValue("l\xC3\xABve-\xF0\x9F\x98\x80", "append", 0, 123456));
  return out;
}

/** name -> frozen snapshot, from the golden file (empty when the file cannot be read). */
inline std::map<std::string, std::string> Goldens() {
  std::map<std::string, std::string> out;
#ifdef LIVE_EVENT_GOLDEN_FILE
  std::ifstream in(LIVE_EVENT_GOLDEN_FILE);
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    const size_t tab = line.find('\t');
    if (tab == std::string::npos) continue;
    out[line.substr(0, tab)] = line.substr(tab + 1);
  }
#endif
  return out;
}

}  // namespace events_test
