#pragma once

/**
 * A failed offline audio view (`pa_acquire_offline_sample_view`) of a feature run, as the one
 * coded error both bridges hand on (Android `so_throw_coded`, iOS `SoRejectIfFailed`):
 * - a missing buffer (`AUDIO_BUFFER_NOT_FOUND`) is the feature's own not-found code;
 * - a bad sample range keeps `AUDIO_INVALID_ARGUMENT`, a buffer that maps a file changed in place
 *   keeps `AUDIO_BUFFER_SOURCE_MODIFIED` (the same codes every other read of the buffer reports).
 */

#include <string>

#include "SoError.h"

inline SoError so_offline_audio_view_error(const char *notFoundCode, const std::string &bufferId,
                                           const std::string &viewCode,
                                           const std::string &viewMessage) {
  SoError err;
  err.fail = BufFail::NotFound;
  if (viewCode == "AUDIO_BUFFER_SOURCE_MODIFIED") {
    err.fail = BufFail::NotRecording;
    err.code = "AUDIO_BUFFER_SOURCE_MODIFIED";
  } else if (viewCode == "AUDIO_INVALID_ARGUMENT") {
    err.fail = BufFail::Internal;
    err.code = "AUDIO_INVALID_ARGUMENT";
  } else {
    err.code = notFoundCode;
    err.message = "Offline audio buffer not found: " + bufferId;
    return err;
  }
  err.message = viewMessage.empty() ? std::string("Failed to read offline audio buffer ") + bufferId
                                    : viewMessage;
  return err;
}
