#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "VideoTypes.h"

struct AVAudioFifo;
struct AVCodecContext;
struct AVFormatContext;
struct AVFrame;
struct AVPacket;
struct AVStream;
struct SwrContext;

namespace sherpa_onnx {
namespace video {

/**
 * Float PCM addressed by frame position (interleaved when `channels()` is 2);
 * frame 0 is output time 0. A source shorter than the export is padded with
 * silence. The export's sound is a mix (`mix::MixPcmSource`): the clip's
 * track cut like the picture, an AudioBuffer, or a `MixPlan`.
 */
class ExportPcmSource {
 public:
  virtual ~ExportPcmSource() = default;
  virtual int sampleRate() const = 0;
  /** 1 or 2. */
  virtual int channels() const { return 1; }
  virtual int64_t frameCount() const = 0;
  /** Copies up to `count` frames from `offset`; returns the frames copied. */
  virtual int64_t Read(int64_t offset, float* dst, int64_t count) = 0;
};

/**
 * Encodes an `ExportPcmSource` into the audio stream of an export (AAC for
 * mp4/mov, Opus for mkv/webm), mono or stereo like the source. The track is exactly `durationUs` long:
 * the source is cut or padded with silence. Audio is written in step with the
 * video (`WriteUntil` before each video packet) so the file is interleaved.
 */
class ExportAudioWriter {
 public:
  ExportAudioWriter();
  ~ExportAudioWriter();
  ExportAudioWriter(const ExportAudioWriter&) = delete;
  ExportAudioWriter& operator=(const ExportAudioWriter&) = delete;

  /**
   * Adds the audio stream to `fmt`; call before `avformat_write_header`.
   * `VIDEO_ENCODER_UNAVAILABLE` when this FFmpeg build has no AAC / Opus encoder.
   */
  Status Open(AVFormatContext* fmt, bool aac, ExportPcmSource* source,
              int64_t durationUs);
  /** Encodes and writes audio up to output time `untilUs`. */
  Status WriteUntil(int64_t untilUs, std::atomic<bool>* cancel);
  /** Writes the rest of the track and flushes the encoder. */
  Status Finish(std::atomic<bool>* cancel);

  /** `Open` succeeded (a failed `Open` leaves the writer closed). */
  bool open() const { return source_ != nullptr; }
  const char* codecName() const;
  int encoderSampleRate() const;

 private:
  Status Feed(int64_t srcUntil, bool flush);
  Status Drain(bool final);
  Status EncodeFrame(AVFrame* frame);

  AVFormatContext* fmt_ = nullptr;
  AVStream* stream_ = nullptr;
  AVCodecContext* enc_ = nullptr;
  SwrContext* swr_ = nullptr;
  AVAudioFifo* fifo_ = nullptr;
  AVFrame* frame_ = nullptr;
  AVPacket* pkt_ = nullptr;
  ExportPcmSource* source_ = nullptr;
  int channels_ = 1;
  int64_t totalSrcFrames_ = 0;
  int64_t totalEncFrames_ = 0;
  int64_t srcPos_ = 0;
  int64_t encPos_ = 0;
  bool flushed_ = false;
  std::vector<float> in_;
  /** One buffer per output plane (one for packed, `channels_` for planar). */
  std::vector<std::vector<uint8_t>> conv_;
};

}  // namespace video
}  // namespace sherpa_onnx
