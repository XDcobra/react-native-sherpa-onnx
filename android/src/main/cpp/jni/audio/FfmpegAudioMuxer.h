#pragma once

// Explicit FFmpeg muxer per audio file format (shared by Android and iOS).
//
// The SDK's FFmpeg builds only a few muxers (wav, mp3, flac, mp4, mov, ogg,
// matroska, webm; adts from the 9.1-2 prebuilts). Guessing the muxer from the
// file name picks `ipod` for `.m4a` and `adts` for `.aac`, which such a build
// may not have, so the output context is allocated by muxer name instead.

#include <string>

extern "C++" {

namespace sherpa {

struct AudioMuxer {
  /** FFmpeg muxer name; null = guess from the file name (unknown formats). */
  const char* muxer = nullptr;
  /** Major brand for the mp4 muxer (`.m4a` files say "M4A "). */
  const char* majorBrand = nullptr;
};

/** Muxer for a `saveAudioAsFile` / convert format hint. */
inline AudioMuxer AudioMuxerForFormat(const std::string& fmt) {
  if (fmt == "wav" || fmt == "wav16k") return {"wav", nullptr};
  if (fmt == "mp3") return {"mp3", nullptr};
  if (fmt == "flac") return {"flac", nullptr};
  // The mp4 muxer writes the same file as `ipod`; only the brand differs.
  if (fmt == "m4a") return {"mp4", "M4A "};
  if (fmt == "aac") return {"adts", nullptr};
  // The ogg muxer also takes .opus / .oga when their own muxers are not built.
  if (fmt == "opus" || fmt == "ogg" || fmt == "oggm") return {"ogg", nullptr};
  if (fmt == "webm") return {"webm", nullptr};
  if (fmt == "mkv") return {"matroska", nullptr};
  return {};
}

}  // namespace sherpa

}  // extern "C++"

#ifdef HAVE_FFMPEG
extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/opt.h>
}

extern "C++" {

namespace sherpa {

/**
 * Allocates the output context for `fmt` at `path`. Returns an empty string on
 * success, else the error message (`*out` stays null) and, when `codeOut` is given, its code:
 * - `ENCODE_FORMAT_UNSUPPORTED` when this FFmpeg build lacks the muxer;
 * - `ENCODE_FORMAT_INIT_FAILED` when FFmpeg cannot allocate the context.
 */
inline std::string AllocAudioOutputContext(AVFormatContext** out,
                                           const std::string& fmt,
                                           const char* path,
                                           std::string* codeOut = nullptr) {
  *out = nullptr;
  const AudioMuxer m = AudioMuxerForFormat(fmt);
  if (m.muxer != nullptr && av_guess_format(m.muxer, nullptr, nullptr) == nullptr) {
    if (codeOut) *codeOut = "ENCODE_FORMAT_UNSUPPORTED";
    return std::string("this FFmpeg build has no ") + m.muxer +
           " muxer (needed for '" + fmt + "')";
  }
  if (avformat_alloc_output_context2(out, nullptr, m.muxer, path) < 0 || *out == nullptr) {
    *out = nullptr;
    if (codeOut) *codeOut = "ENCODE_FORMAT_INIT_FAILED";
    return "Failed to allocate output context";
  }
  if (m.majorBrand != nullptr && (*out)->priv_data != nullptr) {
    av_opt_set((*out)->priv_data, "brand", m.majorBrand, 0);
  }
  return {};
}

}  // namespace sherpa
}  // extern "C++"
#endif  // HAVE_FFMPEG
