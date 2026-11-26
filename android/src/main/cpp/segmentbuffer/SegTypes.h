#pragma once

#include <cstdint>
#include <string>
#include <vector>

/** Frames at `sampleRate` -> whole µs (rounded; int64: an hour is 3.6e9 µs). */
inline int64_t seg_frames_to_us(int64_t frames, int sampleRate) {
  if (sampleRate <= 0 || frames <= 0) return 0;
  return (frames * 1000000LL + sampleRate / 2) / sampleRate;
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
