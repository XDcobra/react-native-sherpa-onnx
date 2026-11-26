#pragma once

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <string>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {

/** Where the encoder priming length of an audio stream came from. */
enum class AudioPrimingSource {
  None,
  /** `codecpar->initial_padding`: Opus pre-skip, Matroska CodecDelay, and
   *  (FFmpeg 9 and later) the MP4 edit list and iTunSMPB tag. */
  InitialPadding,
  /** The edit list: libavformat moves the packets an MP4 edit list cuts before
   *  the stream's start (or a container stores them before 0). */
  EditList,
  /** The iTunSMPB tag of an MP4 without an edit list. */
  ITunSmpb,
};

/** What libavformat exposes about the encoder priming of one audio stream. */
struct AudioPrimingSignals {
  int sampleRate = 0;
  /** `codecpar->initial_padding`. */
  int64_t initialPadding = 0;
  /** Time base of `firstTs` and `startTime`. */
  Rational timeBase;
  /** Timestamp of the stream's first packet in presentation order; INT64_MIN
   *  when there is none. */
  int64_t firstTs = INT64_MIN;
  /** `AVStream::start_time` (the empty lead of an edit list, for late audio);
   *  INT64_MIN when unset. */
  int64_t startTime = INT64_MIN;
  /** Value of the iTunSMPB tag; empty when there is none. */
  std::string iTunSmpb;
};

struct AudioPriming {
  int64_t samples = 0;
  AudioPrimingSource source = AudioPrimingSource::None;
};

/** The priming field of an iTunSMPB value (" 00000000 00000840 ..."), read the
 *  way libavformat reads it; 0 when the value is not one. */
inline int64_t ITunSmpbPrimingSamples(const std::string& value) {
  unsigned int priming = 0;
  unsigned int remainder = 0;
  unsigned long long samples = 0;
  if (std::sscanf(value.c_str(), "%*X %X %X %llX", &priming, &remainder,
                  &samples) != 3) {
    return 0;
  }
  return priming > 0 && priming < 16384 ? static_cast<int64_t>(priming) : 0;
}

/**
 * The number of encoder priming samples the container declares for an audio
 * stream: the samples at its start that are not sound and are dropped. One
 * answer, taken from the first of these that declares any:
 * 1. `initial_padding`;
 * 2. the edit list: the first packet sits before the stream's start (its
 *    `start_time`, or 0), so the samples up to that start are priming. This is
 *    how FFmpeg 8 exposes an MP4 edit list's priming (1024 for AAC from
 *    FFmpeg's encoder, 2112 from Apple's), the same count its first packet's
 *    AV_PKT_DATA_SKIP_SAMPLES carries; FFmpeg 9 reports it as `initial_padding`;
 * 3. the iTunSMPB tag.
 * A stream that declares none has no priming: nothing is guessed from its codec.
 */
inline AudioPriming ResolveAudioPriming(const AudioPrimingSignals& s) {
  if (s.initialPadding > 0) {
    return {s.initialPadding, AudioPrimingSource::InitialPadding};
  }
  if (s.firstTs != INT64_MIN && s.sampleRate > 0 && s.timeBase.num > 0 &&
      s.timeBase.den > 0) {
    const int64_t start =
        s.startTime != INT64_MIN && s.startTime > 0 ? s.startTime : 0;
    if (s.firstTs < start) {
      const long double samples = static_cast<long double>(start - s.firstTs) *
                                  s.timeBase.num * s.sampleRate / s.timeBase.den;
      const int64_t n = static_cast<int64_t>(std::llround(samples));
      if (n > 0) {
        return {n, AudioPrimingSource::EditList};
      }
    }
  }
  const int64_t smpb = ITunSmpbPrimingSamples(s.iTunSmpb);
  if (smpb > 0) {
    return {smpb, AudioPrimingSource::ITunSmpb};
  }
  return {};
}

inline const char* AudioPrimingSourceName(AudioPrimingSource s) {
  switch (s) {
    case AudioPrimingSource::InitialPadding:
      return "initial_padding";
    case AudioPrimingSource::EditList:
      return "edit_list";
    case AudioPrimingSource::ITunSmpb:
      return "iTunSMPB";
    default:
      return "none";
  }
}

}  // namespace video
}  // namespace sherpa_onnx
