#pragma once

/**
 * Code tables of the pipeline starters: one row per module, built by SO_START_CODES("<MODULE>")
 * (`<MODULE>_BUFFER_NOT_FOUND`, `_BUFFER_KIND_MISMATCH`, `_BUFFER_NOT_RECORDING`,
 * `_SAMPLE_RATE_MISMATCH`, `_CHANNEL_COUNT_MISMATCH`). One code per condition, whatever buffer
 * failed: the role is in the message and in SoError::bufferRole (userInfo). A moved live audio
 * buffer is always `AUDIO_BUFFER_INVALIDATED` (so_start_code).
 *
 * No feature logic here: a row is data, looked up by StartCodesId (the Android bridge passes
 * the id as an int). src/__tests__/liveStartModules.test.ts keeps this list, the Kotlin mirror
 * and the release-check starter rows in step.
 */

#include "BufAccess.h"

#include <cstddef>

enum class StartCodesId : int {
  Stt,
  Kws,
  Vad,
  Diarization,
  Enhancement,
  Separation,
  LanguageId,
  AudioTagging,
  SpeakerIdentification,
  Tts,
  Punctuation,
  PcmPlayer,
  Segmentation,
  Count,
};

namespace so_start_codes {

inline constexpr StartCodes kStt = SO_START_CODES("STT");
inline constexpr StartCodes kKws = SO_START_CODES("KWS");
inline constexpr StartCodes kVad = SO_START_CODES("VAD");
inline constexpr StartCodes kDiarization = SO_START_CODES("DIARIZATION");
inline constexpr StartCodes kEnhancement = SO_START_CODES("ENHANCEMENT");
inline constexpr StartCodes kSeparation = SO_START_CODES("SEPARATION");
inline constexpr StartCodes kLanguageId = SO_START_CODES("LANGUAGE_ID");
inline constexpr StartCodes kAudioTagging = SO_START_CODES("AUDIO_TAGGING");
inline constexpr StartCodes kSpeakerIdentification = SO_START_CODES("SPEAKER_IDENTIFICATION");
inline constexpr StartCodes kTts = SO_START_CODES("TTS");
inline constexpr StartCodes kPunctuation = SO_START_CODES("PUNCTUATION");
inline constexpr StartCodes kPcmPlayer = SO_START_CODES("PCM_PLAYER");
/** The segmentation engine attach (not a pipeline starter, same rule). */
inline constexpr StartCodes kSegmentation = SO_START_CODES("SEGMENTATION");

/** Indexed by StartCodesId. */
inline constexpr const StartCodes *kTables[] = {
    &kStt,
    &kKws,
    &kVad,
    &kDiarization,
    &kEnhancement,
    &kSeparation,
    &kLanguageId,
    &kAudioTagging,
    &kSpeakerIdentification,
    &kTts,
    &kPunctuation,
    &kPcmPlayer,
    &kSegmentation,
};

static_assert(sizeof(kTables) / sizeof(kTables[0]) == static_cast<size_t>(StartCodesId::Count),
              "one table per StartCodesId");

constexpr bool AllComplete() {
  for (const StartCodes *t : kTables) {
    if (!so_start_codes_complete(*t)) return false;
  }
  return true;
}
static_assert(AllComplete(), "every start code table sets every field");

}  // namespace so_start_codes

/** The table of `id`, or nullptr for an id out of range (a bridge passing an int). */
inline const StartCodes *so_start_codes_for(int id) {
  if (id < 0 || id >= static_cast<int>(StartCodesId::Count)) return nullptr;
  return so_start_codes::kTables[id];
}

inline const StartCodes &so_start_codes_for(StartCodesId id) {
  return *so_start_codes::kTables[static_cast<int>(id)];
}
