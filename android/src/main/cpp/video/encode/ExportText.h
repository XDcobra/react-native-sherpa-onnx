#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "VideoTypes.h"

struct AVCodecContext;
struct AVFormatContext;
struct AVPacket;
struct AVStream;

namespace sherpa_onnx {
namespace video {

/** Subtitle codec of a text track. */
enum class ExportTextCodec {
  /** 3GPP timed text (tx3g), mp4 / mov. */
  MovText,
  /** SubRip, mkv. */
  Subrip,
  /** ASS / SSA, mkv. */
  Ass,
  /** WebVTT, webm / mkv. */
  WebVtt,
};

const char* ExportTextCodecName(ExportTextCodec codec);
bool ExportTextCodecFromName(const std::string& name, ExportTextCodec* out);
/** The codec a container uses when the track does not name one. */
ExportTextCodec DefaultTextCodecFor(const std::string& format);
bool ContainerSupportsTextCodec(const std::string& format, ExportTextCodec codec);

/**
 * The language code to write for `format`. QuickTime (`mov`) stores
 * Macintosh language codes, which FFmpeg only maps from the ISO 639-2/B
 * spelling, so the 639-2/T codes that differ (`deu`, `fra`, `zho`, …) are
 * written as their /B form there (`ger`, `fre`, `chi`, …).
 */
std::string ContainerLanguageCode(const std::string& format, const std::string& iso639);

/** One subtitle line, `[fromUs, toUs)` on the output timeline. */
struct ExportTextCue {
  int64_t fromUs = 0;
  int64_t toUs = 0;
  /** Plain text; `\n` is a line break. */
  std::string text;
};

/** A switchable subtitle stream of the exported file. */
struct ExportTextTrackSpec {
  ExportTextCodec codec = ExportTextCodec::MovText;
  /** ISO 639-2 code (`deu`, `eng`), empty = undetermined. */
  std::string language;
  std::string title;
  bool isDefault = false;
  std::vector<ExportTextCue> cues;
};

/**
 * Encodes one text track with FFmpeg's subtitle encoder and writes its packets
 * in step with the video (`WriteUntil` before each video packet).
 */
class ExportTextTrackWriter {
 public:
  ExportTextTrackWriter();
  ~ExportTextTrackWriter();
  ExportTextTrackWriter(const ExportTextTrackWriter&) = delete;
  ExportTextTrackWriter& operator=(const ExportTextTrackWriter&) = delete;
  ExportTextTrackWriter(ExportTextTrackWriter&&) noexcept;

  /**
   * Adds the subtitle stream (before the header). Cues are sorted, cut to
   * `durationUs`, and for mov_text cut where the next cue starts (tx3g samples
   * cannot overlap). `VIDEO_ENCODER_UNAVAILABLE` when this FFmpeg build has
   * no encoder for the codec.
   */
  Status Open(AVFormatContext* fmt, const ExportTextTrackSpec& spec,
              int64_t durationUs);
  /** Writes every cue that starts at or before `untilUs`. */
  Status WriteUntil(int64_t untilUs);
  /** Writes the remaining cues. */
  Status Finish();

  int cuesWritten() const { return written_; }

 private:
  Status WriteCue(const ExportTextCue& cue, int readOrder);

  AVFormatContext* fmt_ = nullptr;
  AVStream* stream_ = nullptr;
  AVCodecContext* enc_ = nullptr;
  std::vector<ExportTextCue> cues_;
  size_t next_ = 0;
  int written_ = 0;
  std::vector<uint8_t> buf_;
};

}  // namespace video
}  // namespace sherpa_onnx
