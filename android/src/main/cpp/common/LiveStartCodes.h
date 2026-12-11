#pragma once

/**
 * Code tables of the pipeline starters (one row per starter, plus the roles whose code differs
 * today). They carry TODAY's codes, so a starter that moves onto buf_acquire_start keeps its
 * public codes; the code rename replaces the rows with SO_START_CODES("<MODULE>").
 *
 * Reference is the Android starter where the platforms differ today (the iOS literal is noted).
 * A field for a check the starter does not make today holds the module's name after the
 * rename and is never emitted until a starter asks for that check. Where a starter has no kind
 * check today a wrong-kind id simply was not found, so its kindMismatch repeats notFound.
 *
 * No feature logic here: a row is data, looked up by StartCodesId (the Android bridge passes
 * the id as an int).
 */

#include "BufAccess.h"

#include <cstddef>

enum class StartCodesId : int {
  SttOnline,
  SttOnlineTextOut,
  SttOfflineLive,
  SttOfflineLiveTextOut,
  SttOfflineLiveSegment,
  Kws,
  KwsTextOut,
  Vad,
  Diarization,
  EnhancementOnline,
  EnhancementOfflineLive,
  EnhancementOfflineLiveSegment,
  Separation,
  SeparationSegment,
  LanguageId,
  AudioTagging,
  SpeakerIdentification,
  SpeakerIdentificationSegment,
  TtsLive,
  TtsLiveAudioOut,
  TtsLiveSegment,
  PunctuationOnline,
  PunctuationOfflineLive,
  PunctuationOfflineLiveSegment,
  PcmPlayer,
  Segmentation,
  Count,
};

namespace so_start_codes {

// STT online: audio in (iOS: same); text out.
inline constexpr StartCodes kSttOnline{
    "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND", "STT_PIPELINE_BUFFER_KIND_MISMATCH",
    "STT_PIPELINE_BUFFER_NOT_RECORDING", "STT_PIPELINE_SAMPLE_RATE_MISMATCH",
    "STT_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kSttOnlineTextOut{
    "STT_PIPELINE_TEXT_BUFFER_NOT_FOUND", "STT_PIPELINE_TEXT_BUFFER_NOT_FOUND",
    "STT_PIPELINE_BUFFER_NOT_RECORDING", "STT_PIPELINE_SAMPLE_RATE_MISMATCH",
    "STT_CHANNEL_COUNT_MISMATCH"};

// STT offline-live (iOS today: STT_BUFFER_NOT_FOUND / TEXT_BUFFER_NOT_FOUND /
// STT_INVALID_ARGUMENT for the three roles).
inline constexpr StartCodes kSttOfflineLive{
    "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND", "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
    "STT_INVALID_ARGUMENT", "STT_SAMPLE_RATE_MISMATCH", "STT_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kSttOfflineLiveTextOut{
    "STT_PIPELINE_TEXT_BUFFER_NOT_FOUND", "STT_PIPELINE_TEXT_BUFFER_NOT_FOUND",
    "STT_INVALID_ARGUMENT", "STT_SAMPLE_RATE_MISMATCH", "STT_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kSttOfflineLiveSegment{
    "STT_PIPELINE_SEGMENT_BUFFER_NOT_FOUND", "STT_PIPELINE_SEGMENT_BUFFER_NOT_FOUND",
    "STT_INVALID_ARGUMENT", "STT_SAMPLE_RATE_MISMATCH", "STT_CHANNEL_COUNT_MISMATCH"};

// KWS: audio in (Android compares the rate with a fixed 16000 today); text out.
inline constexpr StartCodes kKws{
    "KWS_PIPELINE_AUDIO_BUFFER_NOT_FOUND", "KWS_PIPELINE_BUFFER_KIND_MISMATCH",
    "KWS_PIPELINE_BUFFER_NOT_RECORDING", "KWS_PIPELINE_SAMPLE_RATE_MISMATCH",
    "KWS_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kKwsTextOut{
    "KWS_PIPELINE_TEXT_BUFFER_NOT_FOUND", "KWS_PIPELINE_TEXT_BUFFER_NOT_FOUND",
    "KWS_PIPELINE_BUFFER_NOT_RECORDING", "KWS_PIPELINE_SAMPLE_RATE_MISMATCH",
    "KWS_CHANNEL_COUNT_MISMATCH"};

// VAD: audio in and segment out.
inline constexpr StartCodes kVad = SO_START_CODES("VAD");

// Diarization streaming: a wrong-kind id is reported as not found today.
inline constexpr StartCodes kDiarization{
    "DIARIZATION_BUFFER_NOT_FOUND", "DIARIZATION_BUFFER_NOT_FOUND",
    "DIARIZATION_BUFFER_NOT_RECORDING", "DIARIZATION_SAMPLE_RATE_MISMATCH",
    "DIARIZATION_CHANNEL_COUNT_MISMATCH"};

// Enhancement online: audio in and out (iOS rate mismatch today: ENHANCEMENT_FAILED).
inline constexpr StartCodes kEnhancementOnline{
    "ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND", "ENHANCEMENT_PIPELINE_BUFFER_KIND_MISMATCH",
    "ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", "ENHANCEMENT_PIPELINE_SAMPLE_RATE_MISMATCH",
    "ENHANCEMENT_CHANNEL_COUNT_MISMATCH"};

// Enhancement offline-live: audio in and out; a missing segment buffer.
inline constexpr StartCodes kEnhancementOfflineLive{
    "ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND", "ENHANCEMENT_PIPELINE_BUFFER_NOT_FOUND",
    "ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", "ENHANCEMENT_PIPELINE_SAMPLE_RATE_MISMATCH",
    "ENHANCEMENT_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kEnhancementOfflineLiveSegment{
    "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
    "ENHANCEMENT_PIPELINE_BUFFER_NOT_RECORDING", "ENHANCEMENT_PIPELINE_SAMPLE_RATE_MISMATCH",
    "ENHANCEMENT_CHANNEL_COUNT_MISMATCH"};

// Separation: audio in, N audio out; a missing segment buffer.
inline constexpr StartCodes kSeparation = SO_START_CODES("SEPARATION");
inline constexpr StartCodes kSeparationSegment{
    "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED", "PIPELINE_OFFLINE_SEGMENTATION_REQUIRED",
    "SEPARATION_BUFFER_NOT_RECORDING", "SEPARATION_SAMPLE_RATE_MISMATCH",
    "SEPARATION_CHANNEL_COUNT_MISMATCH"};

// Spoken language ID: one not-found code for all four roles today.
inline constexpr StartCodes kLanguageId{
    "LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND", "LANGUAGE_ID_AUDIO_BUFFER_NOT_FOUND",
    "LANGUAGE_ID_BUFFER_NOT_RECORDING", "LANGUAGE_ID_SAMPLE_RATE_MISMATCH",
    "LANGUAGE_ID_CHANNEL_COUNT_MISMATCH"};

// Audio tagging: one not-found code for all roles today.
inline constexpr StartCodes kAudioTagging{
    "AUDIO_TAGGING_BUFFER_NOT_FOUND", "AUDIO_TAGGING_BUFFER_NOT_FOUND",
    "AUDIO_TAGGING_BUFFER_NOT_RECORDING", "AUDIO_TAGGING_SAMPLE_RATE_MISMATCH",
    "AUDIO_TAGGING_CHANNEL_COUNT_MISMATCH"};

// Speaker identification: audio in and segment out; segment in.
inline constexpr StartCodes kSpeakerIdentification{
    "SPEAKER_IDENTIFICATION_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
    "SPEAKER_IDENTIFICATION_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
    "SPEAKER_IDENTIFICATION_BUFFER_NOT_RECORDING", "SPEAKER_IDENTIFICATION_SAMPLE_RATE_MISMATCH",
    "SPEAKER_IDENTIFICATION_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kSpeakerIdentificationSegment{
    "SPEAKER_IDENTIFICATION_PIPELINE_SEGMENT_BUFFER_NOT_FOUND",
    "SPEAKER_IDENTIFICATION_PIPELINE_SEGMENT_BUFFER_NOT_FOUND",
    "SPEAKER_IDENTIFICATION_BUFFER_NOT_RECORDING", "SPEAKER_IDENTIFICATION_SAMPLE_RATE_MISMATCH",
    "SPEAKER_IDENTIFICATION_CHANNEL_COUNT_MISMATCH"};

// TTS live: text in; audio out (rate checked against the model); optional segment buffer.
inline constexpr StartCodes kTtsLive{
    "TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND", "TTS_PIPELINE_TEXT_BUFFER_NOT_FOUND",
    "TTS_PIPELINE_BUFFER_NOT_RECORDING", "TTS_PIPELINE_SAMPLE_RATE_MISMATCH",
    "TTS_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kTtsLiveAudioOut{
    "TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND", "TTS_PIPELINE_AUDIO_BUFFER_NOT_FOUND",
    "TTS_PIPELINE_BUFFER_NOT_RECORDING", "TTS_PIPELINE_SAMPLE_RATE_MISMATCH",
    "TTS_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kTtsLiveSegment{
    "SEGMENT_BUFFER_NOT_FOUND", "SEGMENT_BUFFER_NOT_FOUND", "TTS_PIPELINE_BUFFER_NOT_RECORDING",
    "TTS_PIPELINE_SAMPLE_RATE_MISMATCH", "TTS_CHANNEL_COUNT_MISMATCH"};

// Punctuation online: text in and out; a missing buffer is a kind mismatch today.
inline constexpr StartCodes kPunctuationOnline{
    "TEXT_BUFFER_KIND_MISMATCH", "TEXT_BUFFER_KIND_MISMATCH", "TEXT_INVALID_STATE",
    "PUNCTUATION_SAMPLE_RATE_MISMATCH", "PUNCTUATION_CHANNEL_COUNT_MISMATCH"};

// Punctuation offline-live: text in and out; segment (iOS today: PUNCTUATION_INVALID_ARGUMENT).
inline constexpr StartCodes kPunctuationOfflineLive{
    "TEXT_BUFFER_NOT_FOUND", "TEXT_BUFFER_NOT_FOUND", "PUNCTUATION_INVALID_ARGUMENT",
    "PUNCTUATION_SAMPLE_RATE_MISMATCH", "PUNCTUATION_CHANNEL_COUNT_MISMATCH"};
inline constexpr StartCodes kPunctuationOfflineLiveSegment{
    "SEGMENT_BUFFER_NOT_FOUND", "SEGMENT_BUFFER_NOT_FOUND", "PUNCTUATION_INVALID_ARGUMENT",
    "PUNCTUATION_SAMPLE_RATE_MISMATCH", "PUNCTUATION_CHANNEL_COUNT_MISMATCH"};

// PCM player: live or offline audio in; accepts a finished buffer by design.
inline constexpr StartCodes kPcmPlayer{
    "AUDIO_BUFFER_NOT_FOUND", "AUDIO_BUFFER_NOT_FOUND", "PCM_PLAYER_BUFFER_NOT_RECORDING",
    "PCM_PLAYER_SAMPLE_RATE_MISMATCH", "PCM_PLAYER_INVALID_CONFIG"};

// Segmentation engine attach: unknown and finalized share one code today.
inline constexpr StartCodes kSegmentation{
    "SEGMENTATION_BUFFER_STATE_INVALID", "SEGMENTATION_BUFFER_STATE_INVALID",
    "SEGMENTATION_BUFFER_STATE_INVALID", "SEGMENTATION_SAMPLE_RATE_MISMATCH",
    "SEGMENTATION_CHANNEL_COUNT_MISMATCH"};

/** Indexed by StartCodesId. */
inline constexpr const StartCodes *kTables[] = {
    &kSttOnline,
    &kSttOnlineTextOut,
    &kSttOfflineLive,
    &kSttOfflineLiveTextOut,
    &kSttOfflineLiveSegment,
    &kKws,
    &kKwsTextOut,
    &kVad,
    &kDiarization,
    &kEnhancementOnline,
    &kEnhancementOfflineLive,
    &kEnhancementOfflineLiveSegment,
    &kSeparation,
    &kSeparationSegment,
    &kLanguageId,
    &kAudioTagging,
    &kSpeakerIdentification,
    &kSpeakerIdentificationSegment,
    &kTtsLive,
    &kTtsLiveAudioOut,
    &kTtsLiveSegment,
    &kPunctuationOnline,
    &kPunctuationOfflineLive,
    &kPunctuationOfflineLiveSegment,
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
