#pragma once

#include "AudioRegistry.h"

#include <string>
#include <utility>

/// Adopts a producer's audio (a stem, a denoised signal, ...) into an empty offline buffer and labels
/// it with the rate the producer returned it at. The caller's empty buffer may carry another rate
/// (e.g. the input rate), so the buffer's own rate must not be trusted for model-rate output.
/// `Audio` needs `samples` (std::vector<float>) and `sampleRate` (int); `samples` is moved out.
template <typename Audio>
bool pa_adopt_producer_audio_if_empty(const std::string &bufferId, Audio &audio,
                                      std::string *errorCode, std::string *errorMessage) {
  return pa_adopt_offline_samples_if_empty(bufferId, std::move(audio.samples), errorCode,
                                           errorMessage, static_cast<int>(audio.sampleRate));
}
