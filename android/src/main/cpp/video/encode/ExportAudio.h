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
 * Mono float PCM addressed by frame position; frame 0 is output time 0.
 * A source shorter than the export is padded with silence.
 */
class ExportPcmSource {
 public:
  virtual ~ExportPcmSource() = default;
  virtual int sampleRate() const = 0;
  virtual int64_t frameCount() const = 0;
  /** Copies up to `count` frames from `offset`; returns the frames copied. */
  virtual int64_t Read(int64_t offset, float* dst, int64_t count) = 0;
};

/**
 * Pieces of raw float32 mono files laid back to back. Each part covers exactly
 * `length` output frames: `lead` frames of silence, then up to `available`
 * frames from the file, then silence.
 */
class ConcatPcmSource : public ExportPcmSource {
 public:
  struct Part {
    std::string path;
    int64_t lead = 0;
    int64_t available = 0;
    int64_t length = 0;
  };

  explicit ConcatPcmSource(int sampleRate);
  ~ConcatPcmSource() override;
  ConcatPcmSource(const ConcatPcmSource&) = delete;
  ConcatPcmSource& operator=(const ConcatPcmSource&) = delete;

  /** Adds a part; an empty `path` is a part of silence. Opens the file. */
  Status Append(Part part);
  /** Deletes the part files (also done by the destructor). */
  void RemoveFiles();

  int sampleRate() const override { return rate_; }
  int64_t frameCount() const override { return total_; }
  int64_t Read(int64_t offset, float* dst, int64_t count) override;

 private:
  struct Open {
    Part part;
    int fd = -1;
    int64_t outStart = 0;
  };
  int rate_ = 0;
  int64_t total_ = 0;
  std::vector<Open> parts_;
};

/**
 * Encodes an `ExportPcmSource` into the audio stream of an export (AAC for
 * mp4/mov, Opus for mkv/webm), mono. The track is exactly `durationUs` long:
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

  bool open() const { return enc_ != nullptr; }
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
  int64_t totalSrcFrames_ = 0;
  int64_t totalEncFrames_ = 0;
  int64_t srcPos_ = 0;
  int64_t encPos_ = 0;
  bool flushed_ = false;
  std::vector<float> in_;
  std::vector<uint8_t> conv_;
};

}  // namespace video
}  // namespace sherpa_onnx
