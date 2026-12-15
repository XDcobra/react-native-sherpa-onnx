#pragma once

/**
 * The preflight of an offline feature run on offline audio (both platforms, one order, one
 * predicate), as `LiveStartCodes.h` is for the pipeline starters. One row per module holds the
 * codes (data, no logic); the checks run in this order, whatever the module:
 *
 *  1. the instance exists (the bridge, before this header's functions);
 *  2. the input buffer is an offline audio buffer (a buffer of another kind: `bufferKindMismatch`);
 *  3. it exists and its view can be taken (`bufferNotFound`; a bad range keeps
 *     `AUDIO_INVALID_ARGUMENT`, a mapped file changed in place `AUDIO_BUFFER_SOURCE_MODIFIED`);
 *  4. it is mono (`AUDIO_INVALID_ARGUMENT`) and not empty: `sampleCount <= 0 || sampleRate <= 0`
 *     is `bufferEmpty`;
 *  5. an audio output buffer is an offline audio buffer, exists, is in memory and is still empty
 *     (`outputNotEmpty`), the same on both platforms.
 *
 * 6. a segment output is an offline segment buffer (`bufferKindMismatch`), exists
 *    (`bufferNotFound`) and is still empty (`SEGMENT_INVALID_STATE`, the code of the segment
 *    registry's own populate, the same on both platforms): `so_check_offline_segment_out`.
 *
 * A text output keeps its own check after these (`buf_check_offline_text`). src/__tests__/offlineBufferCodedErrors.test.ts keeps every row in step with
 * the TypeScript error catalog.
 */

#include "BufAccess.h"
#include "OfflineAudioViewError.h"

#include <cmath>
#include <memory>
#include <string>

struct OfflineRunCodes {
  const char *bufferNotFound;
  const char *bufferKindMismatch;
  const char *bufferEmpty;
  /** The audio output that is not empty or not in memory; nullptr for a module without one. */
  const char *outputNotEmpty;
};

/** `<P>_BUFFER_NOT_FOUND` etc. by compile-time literal concatenation (the X-17 rule). */
#define SO_OFFLINE_RUN_CODES(P, OUT) \
  OfflineRunCodes { P "_BUFFER_NOT_FOUND", P "_BUFFER_KIND_MISMATCH", P "_BUFFER_EMPTY", OUT }

/** The order of the table; the Android bridge passes the id as an int. */
enum class OfflineRunId : int {
  Stt,
  AudioTagging,
  LanguageId,
  SpeakerEmbedding,
  Separation,
  Enhancement,
  Diarization,
  Tts,
  Vad,
  Alignment,
  Count,
};

namespace so_offline_run {

inline constexpr OfflineRunCodes kStt = SO_OFFLINE_RUN_CODES("STT", nullptr);
inline constexpr OfflineRunCodes kAudioTagging = SO_OFFLINE_RUN_CODES("AUDIO_TAGGING", nullptr);
/** The catalog keeps the audio-qualified empty code of language identification. */
inline constexpr OfflineRunCodes kLanguageId = {"LANGUAGE_ID_BUFFER_NOT_FOUND",
                                                "LANGUAGE_ID_BUFFER_KIND_MISMATCH",
                                                "LANGUAGE_ID_AUDIO_BUFFER_EMPTY", nullptr};
inline constexpr OfflineRunCodes kSpeakerEmbedding =
    SO_OFFLINE_RUN_CODES("SPEAKER_EMBEDDING", nullptr);
inline constexpr OfflineRunCodes kSeparation =
    SO_OFFLINE_RUN_CODES("SEPARATION", "SEPARATION_OUTPUT_NOT_EMPTY");
inline constexpr OfflineRunCodes kEnhancement =
    SO_OFFLINE_RUN_CODES("ENHANCEMENT", "ENHANCEMENT_OUTPUT_NOT_EMPTY");
inline constexpr OfflineRunCodes kDiarization = SO_OFFLINE_RUN_CODES("DIARIZATION", nullptr);
inline constexpr OfflineRunCodes kTts =
    SO_OFFLINE_RUN_CODES("TTS", "TTS_AUDIO_OUT_ALREADY_POPULATED");
inline constexpr OfflineRunCodes kVad = SO_OFFLINE_RUN_CODES("VAD", nullptr);
inline constexpr OfflineRunCodes kAlignment = SO_OFFLINE_RUN_CODES("ALIGNMENT", nullptr);

inline constexpr const OfflineRunCodes *kTables[] = {
    &kStt,         &kAudioTagging, &kLanguageId, &kSpeakerEmbedding, &kSeparation,
    &kEnhancement, &kDiarization,  &kTts,        &kVad,              &kAlignment,
};

static_assert(sizeof(kTables) / sizeof(kTables[0]) == static_cast<size_t>(OfflineRunId::Count),
              "one table per OfflineRunId");

/** Every row has its three input codes: a null one would make a failure read as a success. */
constexpr bool AllInputCodesSet() {
  for (const OfflineRunCodes *row : kTables) {
    if (row->bufferNotFound == nullptr || row->bufferKindMismatch == nullptr ||
        row->bufferEmpty == nullptr) {
      return false;
    }
  }
  return true;
}
static_assert(AllInputCodesSet(), "every OfflineRunCodes row needs bufferNotFound, bufferKindMismatch, bufferEmpty");

}  // namespace so_offline_run

/** The table of `id`, or nullptr for an id out of range (a bridge passing an int). */
inline const OfflineRunCodes *so_offline_run_codes_for(int id) {
  if (id < 0 || id >= static_cast<int>(OfflineRunId::Count)) return nullptr;
  return so_offline_run::kTables[id];
}

inline const OfflineRunCodes &so_offline_run_codes_for(OfflineRunId id) {
  return *so_offline_run::kTables[static_cast<int>(id)];
}

namespace so_offline_run_detail {

inline SoError Fail(BufFail fail, const char *code, std::string message, const std::string &id,
                    const char *role) {
  SoError err;
  err.fail = fail;
  err.code = code;
  err.message = std::move(message);
  err.bufferId = id;
  err.bufferRole = role;
  err.bufferKind = "offlineAudio";
  return err;
}

/**
 * The code of a refused audio output. A module without an `outputNotEmpty` row (no audio output
 * today) falls back to its kind-mismatch code: a failure must never carry a null code (SoError's
 * bool is `code != nullptr`, so it would read as a success).
 */
inline const char *OutputRefusedCode(const OfflineRunCodes &codes) {
  return codes.outputNotEmpty != nullptr ? codes.outputNotEmpty : codes.bufferKindMismatch;
}

/** A buffer that is not an offline audio buffer or does not exist (steps 2 and 3, by kind). */
inline SoError Missing(const OfflineRunCodes &codes, BufFail fail, const std::string &id,
                       const char *role) {
  if (fail == BufFail::KindMismatch) {
    // bufferKind names the kind the buffer is (the one the id was found as), not the kind asked for.
    SoError err = Fail(fail, codes.bufferKindMismatch,
                       "Expected an offline audio buffer, got a buffer of another kind: " + id, id,
                       role);
    err.bufferKind = so_actual_kind_name(id, sobuf::BufKind::OfflineAudio);
    return err;
  }
  return Fail(BufFail::NotFound, codes.bufferNotFound, "Offline audio buffer not found: " + id, id,
              role);
}

inline SoError CheckMonoInput(int channelCount, const std::string &id) {
  if (channelCount == 1) return {};
  return Fail(BufFail::ChannelCountMismatch, "AUDIO_INVALID_ARGUMENT",
              "Offline inference requires a mono audio buffer: " + id, id, "input");
}

}  // namespace so_offline_run_detail

/**
 * Steps 2-4 and the view of the input: `*out` is the sample view of `[startSample,
 * endSampleExclusive)` (both < 0 = the whole buffer) when the result is a success.
 */
inline SoError so_acquire_offline_input(const OfflineRunCodes &codes, const std::string &bufferId,
                                        int startSample, int endSampleExclusive,
                                        PaOfflineSampleView *out) {
  std::shared_ptr<PaOfflineEntry> entry;
  const BufFail fail = buf_check_offline_audio(bufferId, sobuf::AudioExpect{}, &entry);
  if (fail != BufFail::None) {
    return so_offline_run_detail::Missing(codes, fail, bufferId, "input");
  }
  std::string viewCode;
  std::string viewMessage;
  if (!pa_acquire_offline_sample_view(bufferId, startSample, endSampleExclusive, out, &viewCode,
                                      &viewMessage)) {
    SoError err = so_offline_audio_view_error(codes.bufferNotFound, bufferId, viewCode, viewMessage);
    err.bufferId = bufferId;
    err.bufferRole = "input";
    err.bufferKind = "offlineAudio";
    return err;
  }
  if (auto err = so_offline_run_detail::CheckMonoInput(out->entry->channelCount, bufferId)) {
    *out = PaOfflineSampleView{};
    return err;
  }
  if (out->count == 0 || out->sampleRate <= 0 || out->data == nullptr) {
    return so_offline_run_detail::Fail(BufFail::Empty, codes.bufferEmpty,
                                       "Audio buffer is empty: " + bufferId, bufferId, "input");
  }
  return SoError{};
}

/**
 * A sample range as the caller gave it: no range (the whole buffer), or both bounds as the numbers
 * of the TypeScript call (fractions, negative values and values past the end all arrive here).
 */
struct SoSampleRange {
  bool has = false;
  double start = 0;
  double end = 0;
};

/**
 * Clamps [range] to a buffer of `numSamples` samples, once for every module (the bridges pass the
 * raw numbers and never clamp themselves): both bounds are floored, `start` is at least 0 and at
 * most `numSamples`, `end` is at least `start` and at most `numSamples`. A bound that is not a
 * number counts as 0. Without a range the result is (-1, -1), the whole buffer. Returns true when
 * the clamped range holds at least one sample (or there is no range).
 */
inline bool so_clamp_sample_range(const SoSampleRange &range, int numSamples, int *start,
                                  int *end) {
  if (!range.has) {
    *start = -1;
    *end = -1;
    return true;
  }
  const double total = numSamples > 0 ? static_cast<double>(numSamples) : 0.0;
  auto clamp = [total](double v, double lo) {
    double f = std::floor(v);
    if (!(f > lo)) f = lo;  // also a NaN
    return f > total ? total : f;
  };
  const double s = clamp(range.start, 0.0);
  const double e = clamp(range.end, s);
  *start = static_cast<int>(s);
  *end = static_cast<int>(e);
  return *end > *start;
}

/**
 * [so_acquire_offline_input] for a caller range (see [so_clamp_sample_range]): the range is clamped
 * here, against the buffer. A range that clamps to no sample is not an error: `*rangeEmpty` is true,
 * `out->sampleRate` is set and `out->count` is 0 (the module answers an empty result). Without a
 * range this is the whole-buffer acquire.
 */
inline SoError so_acquire_offline_input(const OfflineRunCodes &codes, const std::string &bufferId,
                                        const SoSampleRange &range, PaOfflineSampleView *out,
                                        bool *rangeEmpty) {
  *rangeEmpty = false;
  if (!range.has) return so_acquire_offline_input(codes, bufferId, -1, -1, out);
  std::shared_ptr<PaOfflineEntry> entry;
  const BufFail fail = buf_check_offline_audio(bufferId, sobuf::AudioExpect{}, &entry);
  if (fail != BufFail::None) {
    return so_offline_run_detail::Missing(codes, fail, bufferId, "input");
  }
  int start = 0;
  int end = 0;
  if (so_clamp_sample_range(range, entry->numSamples(), &start, &end) ||
      entry->numSamples() <= 0) {
    // A non-empty range, or an empty buffer (the whole-buffer acquire answers `bufferEmpty`).
    return so_acquire_offline_input(codes, bufferId, start, end, out);
  }
  *out = PaOfflineSampleView{};
  if (auto err = so_offline_run_detail::CheckMonoInput(entry->channelCount, bufferId)) return err;
  out->sampleRate = entry->sampleRate;
  *rangeEmpty = true;
  return SoError{};
}

/**
 * Step 5: an audio output of the run. `requireInMemory` is set for every output the run fills
 * (Enhancement, Separation stems, TTS): a file-backed buffer is `outputNotEmpty`, as is one that
 * already holds samples.
 */
inline SoError so_check_offline_audio_out(const OfflineRunCodes &codes, const std::string &bufferId,
                                          bool requireInMemory) {
  std::shared_ptr<PaOfflineEntry> entry;
  const BufFail fail = buf_check_offline_audio(bufferId, sobuf::AudioExpect{}, &entry);
  if (fail != BufFail::None) {
    return so_offline_run_detail::Missing(codes, fail, bufferId, "output");
  }
  if (requireInMemory && entry->isMmapBacked()) {
    return so_offline_run_detail::Fail(BufFail::OutputNotEmpty,
                                       so_offline_run_detail::OutputRefusedCode(codes),
                                       "Output buffer must be an in-memory offline buffer: " +
                                           bufferId,
                                       bufferId, "output");
  }
  if (entry->numSamples() != 0) {
    return so_offline_run_detail::Fail(BufFail::OutputNotEmpty,
                                       so_offline_run_detail::OutputRefusedCode(codes),
                                       "Output offline audio buffer must be empty: " + bufferId,
                                       bufferId, "output");
  }
  return SoError{};
}

/** The code of a segment output that is already populated (the registry's populate uses it too). */
inline constexpr const char *kSegmentOutNotEmptyCode = "SEGMENT_INVALID_STATE";

/**
 * Step 6: a segment output of the run. It must be an offline segment buffer that exists and holds
 * no segments yet, before the run starts (a run that fills it later cannot be undone).
 */
inline SoError so_check_offline_segment_out(const OfflineRunCodes &codes,
                                            const std::string &bufferId) {
  std::shared_ptr<SegOfflineEntry> entry;
  const BufFail fail = buf_check_offline_seg(bufferId, &entry);
  if (fail == BufFail::KindMismatch) {
    SoError err = so_offline_run_detail::Fail(
        fail, codes.bufferKindMismatch,
        "Expected an offline segment buffer, got a buffer of another kind: " + bufferId, bufferId,
        "output");
    err.bufferKind = so_actual_kind_name(bufferId, sobuf::BufKind::OfflineSeg);
    return err;
  }
  if (fail != BufFail::None) {
    SoError err = so_offline_run_detail::Fail(
        BufFail::NotFound, codes.bufferNotFound, "Offline segment buffer not found: " + bufferId,
        bufferId, "output");
    err.bufferKind = "offlineSegment";
    return err;
  }
  if (entry->populated || !entry->segments.empty()) {
    SoError err = so_offline_run_detail::Fail(
        BufFail::OutputNotEmpty, kSegmentOutNotEmptyCode,
        "Offline segment buffer already populated: " + bufferId, bufferId, "output");
    err.bufferKind = "offlineSegment";
    return err;
  }
  return SoError{};
}

/**
 * Steps 2-6 for a bridge that only needs the verdict before it starts (the Android helpers take
 * the view again inside the JNI run). An empty `audioInId` / `audioOutId` / `segmentOutId` skips that buffer.
 */
inline SoError so_preflight_offline_audio(const OfflineRunCodes &codes,
                                          const std::string &audioInId, int startSample,
                                          int endSampleExclusive, const std::string &audioOutId,
                                          bool outRequireInMemory,
                                          const std::string &segmentOutId = std::string()) {
  if (!audioInId.empty()) {
    PaOfflineSampleView view;
    SoError err = so_acquire_offline_input(codes, audioInId, startSample, endSampleExclusive, &view);
    if (err) return err;
  }
  if (!audioOutId.empty()) {
    SoError err = so_check_offline_audio_out(codes, audioOutId, outRequireInMemory);
    if (err) return err;
  }
  if (!segmentOutId.empty()) {
    SoError err = so_check_offline_segment_out(codes, segmentOutId);
    if (err) return err;
  }
  return SoError{};
}
