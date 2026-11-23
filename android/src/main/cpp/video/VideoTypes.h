#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sherpa_onnx {
namespace video {

inline constexpr int kAlignBytes = 64;

inline int AlignUp(int value, int align = kAlignBytes) {
  if (value <= 0 || align <= 1) {
    return value;
  }
  return (value + align - 1) & ~(align - 1);
}

inline const char* kErrInvalidArgument = "VIDEO_INVALID_ARGUMENT";
inline const char* kErrBufferNotFound = "VIDEO_BUFFER_NOT_FOUND";
inline const char* kErrKindMismatch = "VIDEO_BUFFER_KIND_MISMATCH";
inline const char* kErrInvalidState = "VIDEO_BUFFER_INVALID_STATE";
inline const char* kErrFfmpegDisabled = "VIDEO_FFMPEG_DISABLED";
inline const char* kErrContainerUnsupported = "VIDEO_CONTAINER_UNSUPPORTED";
inline const char* kErrNoVideoTrack = "VIDEO_NO_VIDEO_TRACK";
inline const char* kErrCodecUnsupported = "VIDEO_CODEC_UNSUPPORTED";
inline const char* kErrDecoderUnavailable = "VIDEO_DECODER_UNAVAILABLE";
inline const char* kErrDecoderBusy = "VIDEO_DECODER_BUSY";
inline const char* kErrDecodeFailed = "VIDEO_DECODE_FAILED";
inline const char* kErrFrameOutOfRange = "VIDEO_FRAME_OUT_OF_RANGE";
inline const char* kErrFrameEvicted = "VIDEO_FRAME_EVICTED";
inline const char* kErrMemoryBudget = "VIDEO_MEMORY_BUDGET_EXCEEDED";
inline const char* kErrSpoolIo = "VIDEO_SPOOL_IO";
inline const char* kErrCancelled = "VIDEO_CANCELLED";
inline const char* kErrFileCorrupt = "VIDEO_FILE_CORRUPT";
inline const char* kErrDurationUnknown = "VIDEO_DURATION_UNKNOWN";
inline const char* kErrPreviewDecoderBusy = "VIDEO_PREVIEW_DECODER_BUSY";
inline const char* kErrPreviewNotFound = "VIDEO_PREVIEW_NOT_FOUND";
inline const char* kErrPreviewReleased = "VIDEO_PREVIEW_RELEASED";
inline const char* kErrPreviewInvalidState = "VIDEO_PREVIEW_INVALID_STATE";
inline const char* kErrPreviewInvalidArgument = "VIDEO_PREVIEW_INVALID_ARGUMENT";
inline const char* kErrPreviewRenderFailed = "VIDEO_PREVIEW_RENDER_FAILED";
inline const char* kErrPreviewAudioUnsupported = "VIDEO_PREVIEW_AUDIO_UNSUPPORTED";
inline const char* kErrPreviewAudioOutputFailed = "VIDEO_PREVIEW_AUDIO_OUTPUT_FAILED";
inline const char* kErrTryAgain = "VIDEO_TRY_AGAIN";
inline const char* kErrNoAudioTrack = "VIDEO_NO_AUDIO_TRACK";
inline const char* kErrAudioCodecUnsupported = "VIDEO_AUDIO_CODEC_UNSUPPORTED";
inline const char* kErrAudioDecodeFailed = "VIDEO_AUDIO_DECODE_FAILED";
inline const char* kErrEncoderUnavailable = "VIDEO_ENCODER_UNAVAILABLE";
inline const char* kErrEncoderBusy = "VIDEO_ENCODER_BUSY";
inline const char* kErrEncodeFailed = "VIDEO_ENCODE_FAILED";
inline const char* kErrSwDecoderDisabled = "VIDEO_SW_DECODER_DISABLED";
inline const char* kErrSwEncoderDisabled = "VIDEO_SW_ENCODER_DISABLED";

struct Status {
  bool ok = true;
  std::string errorCode;
  std::string errorMessage;
  std::string codecReason;
  std::string codecAttempts;
  std::string codecTier;

  static Status Ok() { return {}; }
  static Status Fail(const char* code, std::string message) {
    Status s;
    s.ok = false;
    s.errorCode = code ? code : kErrInvalidArgument;
    s.errorMessage = std::move(message);
    return s;
  }
};

template <typename T>
struct Result {
  Status status;
  T value{};
  bool ok() const { return status.ok; }
};

enum class VideoCodec { H264, Hevc, Vp9 };

enum class AudioCodec : uint32_t {
  Aac = 1,
  Mp3 = 2,
  Opus = 3,
  Vorbis = 4,
  Flac = 5,
  PcmS16le = 6,
  PcmF32le = 7,
  Unsupported = 255
};

enum class ColorMatrix { Bt601, Bt709, Bt2020 };

enum class ColorRange { Limited, Full };

enum class VideoPixelFormat { Nv12, Gray8, Rgb24 };

enum class SeekMode { Keyframe, Accurate, ClosestKeyframe };

enum class SamplingMode { All, Fps, StrideUs, Keyframes, Uniform, Times };

enum class LagPolicy { DropToLatestKeyframe, Error, Block };

enum class MemoryPressureLevel { Moderate, Critical };

enum class VideoKind { Offline, Live };

enum class VideoBufferState { Immutable, Recording, Finished };

enum class VideoStorageKind { Container, Ring, Spool };

enum class IndexState { Complete, Building };

enum class VideoRamClass { Low, Mid, High, VeryHigh };

struct VideoTransform {
  int rotationDegrees = 0;  // 0, 90, 180, 270 (clockwise display)
  bool mirrorHorizontal = false;
};

struct Rational {
  int num = 0;
  int den = 1;
};

struct AudioTrackInfo {
  AudioCodec codec = AudioCodec::Unsupported;
  std::string codecName;
  int sampleRate = 0;
  int channels = 0;
  uint64_t channelLayoutMask = 0;
  int frameSize = 0;
  int64_t initialPaddingSamples = 0;
  /** pts of the first packet of the stream (the one that carries the priming);
   *  INT64_MIN when the demuxer did not set it. */
  int64_t startUs = INT64_MIN;
  Rational timeBase;
  std::vector<uint8_t> extradata;
  bool decodable = false;
};

struct AudioPacketEntry {
  int64_t ptsUs = 0;
  int32_t durationUs = 0;
  uint32_t size = 0;
  int64_t fileOffset = -1;
};

struct VideoTrackInfo {
  VideoCodec codec = VideoCodec::H264;
  int codedWidth = 0;
  int codedHeight = 0;
  int displayWidth = 0;
  int displayHeight = 0;
  VideoTransform transform;
  ColorMatrix matrix = ColorMatrix::Bt601;
  ColorRange range = ColorRange::Limited;
  /** Bits per luma sample of the coded stream (8 or 10). */
  int bitDepth = 8;
  Rational nominalFps;
  bool variableFrameRate = false;
  std::vector<uint8_t> codecConfig;
};

enum SampleFlags : uint32_t {
  kSampleKey = 1u << 0,
  kSampleNonRef = 1u << 1,
  kSampleDiscontinuity = 1u << 2,
};

struct SampleEntry {
  int64_t ptsUs = 0;
  int64_t dtsUs = 0;
  int64_t fileOffset = -1;
  uint32_t size = 0;
  uint32_t flags = 0;
};

struct EncodedPacket {
  int64_t ptsUs = 0;
  int64_t dtsUs = 0;
  uint32_t flags = 0;
  std::vector<uint8_t> payload;
};

struct PlaneView {
  const uint8_t* data = nullptr;
  int stride = 0;
};

struct Nv12View {
  PlaneView y;
  PlaneView uv;
  int width = 0;
  int height = 0;
};

struct MutablePlane {
  uint8_t* data = nullptr;
  int stride = 0;
};

struct MutableNv12 {
  MutablePlane y;
  MutablePlane uv;
  int width = 0;
  int height = 0;
};

struct PackedPlane {
  uint8_t* data = nullptr;
  int stride = 0;
  int width = 0;
  int height = 0;
};

struct VideoFrameView {
  const uint8_t* plane[3] = {nullptr, nullptr, nullptr};
  int stride[3] = {0, 0, 0};
  int width = 0;
  int height = 0;
  VideoPixelFormat format = VideoPixelFormat::Nv12;
  int64_t ptsUs = 0;
  int64_t frameIndex = -1;
};

struct FrameRequest {
  int64_t ptsUs = 0;
  SeekMode mode = SeekMode::Accurate;
  VideoPixelFormat format = VideoPixelFormat::Nv12;
  int maxSide = 0;
  bool applyTransform = true;
  bool packed = false;
  /**
   * False: the caller reads this frame once (forward-only pass such as an
   * export). The frame leaves the decoded cache when its lease is released
   * and a converted copy is not cached.
   */
  bool retainInCache = true;
};

struct IterateRequest {
  int64_t startUs = 0;
  int64_t endUs = -1;
  SamplingMode sampling = SamplingMode::All;
  double fps = 0;
  int64_t strideUs = 0;
  int uniformCount = 0;
  std::vector<int64_t> timesUs;
  VideoPixelFormat format = VideoPixelFormat::Nv12;
  int maxSide = 0;
  bool applyTransform = true;
  bool packed = false;
  /** See FrameRequest::retainInCache; applied to every frame of the pass. */
  bool retainInCache = true;
  LagPolicy lagPolicy = LagPolicy::DropToLatestKeyframe;
};

/** Round maxSide up to the analysis-size ladder (320/640/960/1280/full). */
inline int AnalysisSizeBucket(int maxSide) {
  if (maxSide <= 0) {
    return 0;
  }
  static constexpr int kBuckets[] = {320, 640, 960, 1280};
  for (int b : kBuckets) {
    if (maxSide <= b) {
      return b;
    }
  }
  return 0;
}

struct TimeRange {
  int64_t startUs = 0;
  int64_t endUs = 0;
};

struct VideoBufferInfo {
  std::string bufferId;
  VideoKind kind = VideoKind::Offline;
  VideoBufferState state = VideoBufferState::Immutable;
  VideoStorageKind storageKind = VideoStorageKind::Container;
  VideoTrackInfo track;
  int64_t frameCount = 0;
  bool frameCountExact = true;
  IndexState indexState = IndexState::Complete;
  TimeRange seekableRange;
  TimeRange ringRange;
  TimeRange spoolRange;
  int64_t liveEdgeUs = -1;
  int64_t totalFramesWritten = 0;
  int64_t ringEvictedFrames = 0;
  bool hasActiveSpool = false;
  std::optional<AudioTrackInfo> audio;
  TimeRange audioRange;
  int64_t audioPacketsWritten = 0;
  /** Sticky decoder decision JSON, empty if no session is open. */
  std::string decoderJson;
};

inline const char* AudioCodecName(AudioCodec c) {
  switch (c) {
    case AudioCodec::Aac:
      return "aac";
    case AudioCodec::Mp3:
      return "mp3";
    case AudioCodec::Opus:
      return "opus";
    case AudioCodec::Vorbis:
      return "vorbis";
    case AudioCodec::Flac:
      return "flac";
    case AudioCodec::PcmS16le:
      return "pcm_s16le";
    case AudioCodec::PcmF32le:
      return "pcm_f32le";
    default:
      return "unsupported";
  }
};

inline const char* VideoCodecName(VideoCodec c) {
  switch (c) {
    case VideoCodec::Hevc:
      return "hevc";
    case VideoCodec::Vp9:
      return "vp9";
    case VideoCodec::H264:
    default:
      return "h264";
  }
}

inline const char* VideoCodecMime(VideoCodec c) {
  switch (c) {
    case VideoCodec::Hevc:
      return "video/hevc";
    case VideoCodec::Vp9:
      return "video/x-vnd.on2.vp9";
    case VideoCodec::H264:
    default:
      return "video/avc";
  }
}

inline uint32_t VideoCodecSpoolId(VideoCodec c) {
  switch (c) {
    case VideoCodec::Hevc:
      return 1;
    case VideoCodec::Vp9:
      return 2;
    case VideoCodec::H264:
    default:
      return 0;
  }
}

inline bool VideoCodecFromName(const std::string& name, VideoCodec* out) {
  if (out == nullptr) {
    return false;
  }
  if (name == "hevc") {
    *out = VideoCodec::Hevc;
    return true;
  }
  if (name == "vp9") {
    *out = VideoCodec::Vp9;
    return true;
  }
  if (name == "h264") {
    *out = VideoCodec::H264;
    return true;
  }
  return false;
}

inline ColorMatrix InferColorMatrix(int height, ColorMatrix specified,
                                    bool specifiedSet) {
  if (specifiedSet) {
    return specified;
  }
  return height >= 720 ? ColorMatrix::Bt709 : ColorMatrix::Bt601;
}

}  // namespace video
}  // namespace sherpa_onnx
