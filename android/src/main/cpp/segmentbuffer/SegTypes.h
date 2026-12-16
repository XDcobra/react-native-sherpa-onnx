#pragma once

#include "../common/TimeConv.h"

#include <cstdint>
#include <string>
#include <vector>

inline int64_t seg_frames_to_us(int64_t frames, int sampleRate) {
  return so::FramesToUs(frames, sampleRate);
}

struct SegRecord {
  std::string id;
  std::string kind;
  std::string sourceAudioBufferId;
  int startSample = 0;
  int endSample = 0;
  int sampleRate = 0;
  /** Segment length in µs (from its samples unless the writer set it). */
  int64_t durationUs = 0;
  bool hasConfidence = false;
  double confidence = 0.0;
  std::string payloadJson;
};

struct SegOfflineEntry {
  std::string bufferId;
  std::vector<SegRecord> segments;
  std::string sourceAudioBufferId;
  bool populated = false;
};
