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
/** E24: a composition needs more video decoders at once than the device runs (`DecoderBudget`). */
inline const char* kErrDecoderBudget = "VIDEO_DECODER_BUDGET_EXCEEDED";
/** E25: `dynamicRange: 'keepHdr'` on a device without a 10-bit HEVC encoder path (`getHdrExportSupport`). */
inline const char* kErrHdrExportUnsupported = "VIDEO_HDR_EXPORT_UNSUPPORTED";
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
inline const char* kErrPreviewDestroyed = "VIDEO_PREVIEW_DESTROYED";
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
/** The GPU compositor cannot run: no OpenGL ES 3.0 context, no Metal device. */
inline const char* kErrGpuUnavailable = "VIDEO_GPU_UNAVAILABLE";
/** Internal (G5): the GPU refused work (iOS background); the export pauses. */
inline const char* kErrGpuPaused = "VIDEO_GPU_PAUSED";
/** Internal (G5): an export broken by a pause starts over (one retry). */
inline const char* kErrExportRestart = "VIDEO_EXPORT_RESTART";
/** The platform text engine is missing or failed on a text (E26): change or drop the texts. */
inline const char* kErrComposeTextFailed = "VIDEO_COMPOSE_TEXT_FAILED";
/**
 * A compositor or encoder pipeline invariant failed (a sink, a readback ring, an encoder
 * input or a source that is not open): an SDK bug; retrying may help.
 */
inline const char* kErrComposeInternal = "VIDEO_COMPOSE_INTERNAL_ERROR";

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

/** The first iOS with VideoToolbox's software decoder / encoder (`vt.sw`). */
inline constexpr const char* kVtSoftwareDecodeMinOs = "iOS 17.0";
inline constexpr const char* kVtSoftwareEncodeMinOs = "iOS 17.4";

// VideoToolbox software decode needs iOS 17, software encode iOS 17.4. Kept
// free of Apple (and codec) headers so the code mapping is host-testable; the
// .mm passes `@available(iOS 17.0, *)` / `@available(iOS 17.4, *)`. Worded as
// `codec::OsTooOldMessage`: the reason, the provider, what it needs.
inline Status VtSoftwareDecodeOsGate(bool osAtLeast17, const std::string& codec) {
  if (osAtLeast17) return Status::Ok();
  return Status::Fail(kErrDecoderUnavailable, "os-too-old: vt.sw " + codec +
                                                  " decode needs " + kVtSoftwareDecodeMinOs);
}

inline Status VtSoftwareEncodeOsGate(bool osAtLeast174, const std::string& codec) {
  if (osAtLeast174) return Status::Ok();
  return Status::Fail(kErrEncoderUnavailable, "os-too-old: vt.sw " + codec +
                                                  " encode needs " + kVtSoftwareEncodeMinOs);
}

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

/**
 * How the Y/UV values of one NV12 buffer have to be read to get RGB: the
 * matrix and the range of the buffer as the decoder hands it out, which is not
 * always the range the stream says (a decoder may have rescaled it).
 */
struct YuvEncoding {
  ColorMatrix matrix = ColorMatrix::Bt601;
  ColorRange range = ColorRange::Limited;
};

/**
 * Colour description as a stream signals it: ITU-T H.273 code points, which
 * are the same numbers as FFmpeg's `AVCOL_PRI_*`, `AVCOL_TRC_*` and
 * `AVCOL_SPC_*`. 2 means "unspecified" for primaries, transfer and matrix,
 * 0 for range. Range uses FFmpeg's numbering: 1 limited (MPEG), 2 full (JPEG).
 * Unlike `ColorMatrix` / `ColorRange` (what the pipeline assumes when it has
 * to convert pixels) this records only what the source really said, so an
 * export never invents a description.
 */
struct ColorDescription {
  int primaries = 2;
  int transfer = 2;
  int matrix = 2;
  int range = 0;

  bool any() const {
    return primaries != 2 || transfer != 2 || matrix != 2 || range != 0;
  }
  bool operator==(const ColorDescription& o) const {
    return primaries == o.primaries && transfer == o.transfer &&
           matrix == o.matrix && range == o.range;
  }
};

/**
 * A container's colour tags with the stream's own (SPS / VUI) filling what the
 * container left unspecified. The container wins field by field: MP4 / MOV
 * `colr` or Matroska `Colour` is what the muxer deliberately wrote, while the
 * VUI is what the encoder said.
 */
inline ColorDescription FillUnspecifiedColour(ColorDescription container,
                                              const ColorDescription& vui) {
  if (container.primaries == 2) container.primaries = vui.primaries;
  if (container.transfer == 2) container.transfer = vui.transfer;
  if (container.matrix == 2) container.matrix = vui.matrix;
  if (container.range == 0) container.range = vui.range;
  return container;
}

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
  /** Encoder priming the container declares (ResolveAudioPriming): dropped at
   *  the stream's start by every decode path. 0 when it declares none. */
  int64_t initialPaddingSamples = 0;
  /** pts of the first packet of the stream (the one that carries the priming);
   *  INT64_MIN when the demuxer did not set it. */
  int64_t startUs = INT64_MIN;
  Rational timeBase;
  std::vector<uint8_t> extradata;
  bool decodable = false;
};

/**
 * Media time of the first real sample of an audio stream whose first packet is at
 * `timelineStartUs`: the decoder drops the encoder priming (`initialPaddingSamples`,
 * 1024 for AAC from FFmpeg's encoder, so the timeline starts about -21333 us at
 * 48 kHz) and the sample after it carries its own time. Counted in whole frames, so
 * a range that starts there is exact. Streams without priming: `timelineStartUs`.
 */
inline int64_t FirstRealAudioSampleUs(const AudioTrackInfo& track, int64_t timelineStartUs) {
  const int64_t first = track.startUs != INT64_MIN ? track.startUs : timelineStartUs;
  if (track.initialPaddingSamples <= 0 || track.sampleRate <= 0) {
    return first;
  }
  const double rate = static_cast<double>(track.sampleRate);
  const double frame = static_cast<double>(first) * rate / 1e6;
  const int64_t firstFrame =
      static_cast<int64_t>(frame >= 0 ? frame + 0.5 : frame - 0.5) + track.initialPaddingSamples;
  const double us = static_cast<double>(firstFrame) * 1e6 / rate;
  return static_cast<int64_t>(us >= 0 ? us + 0.5 : us - 0.5);
}

struct AudioPacketEntry {
  int64_t ptsUs = 0;
  int32_t durationUs = 0;
  uint32_t size = 0;
  int64_t fileOffset = -1;
};

/**
 * E25: HDR static metadata of a stream (SMPTE ST 2086 mastering display,
 * CTA-861.3 content light level), from the container (mp4 `mdcv` / `clli`,
 * Matroska `MasteringMetadata`) or the bitstream's SEI.
 */
struct HdrStaticInfo {
  bool hasMastering = false;
  /** CIE 1931 x, y of the display's red, green, blue and white point. */
  double primaries[8] = {0, 0, 0, 0, 0, 0, 0, 0};
  double maxLuminance = 0;  // cd/m2
  double minLuminance = 0;  // cd/m2
  bool hasContentLight = false;
  int maxCll = 0;   // cd/m2
  int maxFall = 0;  // cd/m2
};

/** E25: a Dolby Vision configuration record (`dvcC` / `dvvC` / Matroska block addition). */
struct DolbyVisionConfig {
  /** -1 = no Dolby Vision. */
  int profile = -1;
  int level = 0;
  /** `dv_bl_signal_compatibility_id`: 1 HDR10, 2 SDR, 4 HLG, 0 none (profile 5). */
  int compatibility = 0;
  bool rpu = false;
  bool enhancementLayer = false;
  bool baseLayer = false;
};

/** E25: a log curve the stream declares outside H.273 (Apple's log transfer function key). */
enum class StreamLogCurve { None, AppleLog, AppleLog2 };

struct VideoTrackInfo {
  VideoCodec codec = VideoCodec::H264;
  int codedWidth = 0;
  int codedHeight = 0;
  int displayWidth = 0;
  int displayHeight = 0;
  VideoTransform transform;
  ColorMatrix matrix = ColorMatrix::Bt601;
  ColorRange range = ColorRange::Limited;
  /** What the stream (VUI or container) says, without any default filled in. */
  ColorDescription color;
  /** Bits per luma sample of the coded stream (8 or 10). */
  int bitDepth = 8;
  /** E25: HDR metadata, Dolby Vision, log curve (detection; none by default). */
  HdrStaticInfo hdr;
  DolbyVisionConfig dolbyVision;
  StreamLogCurve log = StreamLogCurve::None;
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
  /** Audio: how long the packet plays (the demuxer's timeline entry: the last
   *  one ends at the declared end); 0 when not known. A live buffer's audio
   *  timeline keeps it, so its audio ends where the source's does. */
  int64_t durationUs = 0;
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
  /**
   * How the Y / UV values of an NV12 frame read: the matrix and the range of
   * the buffer as the decoder that produced it handed it out. Set for every
   * frame a decoded-frame cache holds, so a frame is converted with its own
   * encoding even when a later frame came from another decoder.
   */
  YuvEncoding encoding;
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

/**
 * The description an export writes for the pixels it hands to the encoder.
 * The export path moves NV12 from the decoder to the encoder (scaling,
 * rotation and 10-bit to 8-bit narrowing included) without changing the YUV
 * matrix or the transfer curve, so the output keeps the source's description
 * field by field. What the source left unspecified stays unspecified: nothing
 * is guessed from the frame size. A 10-bit HDR source narrowed by the FFmpeg
 * decoder keeps its transfer curve in the 8-bit pixels, so it is still tagged
 * PQ / HLG.
 *
 * Two fields follow the decoder that really delivers the pixels, because a
 * decoder may not hand over what the stream says:
 *  - `decoderRange` is `DecoderBackend::OutputRange()`: a decoder that rescales
 *    (VideoToolbox is asked for video range, the emulator's host decoder gives
 *    video range, a vendor decoder may report its own `color-range`) makes the
 *    pixels that range, so a range the source declared is replaced by it. A
 *    source that declared no range stays untagged.
 *  - `decoderKeepsHdrTransfer` is false where a 10-bit source is narrowed by a
 *    decoder whose handling of an HDR curve is not under this code's control
 *    (VideoToolbox); the transfer of such a source is then left unspecified.
 * No decoder changes the matrix.
 */
inline ColorDescription ExportColorDescription(
    const VideoTrackInfo& source, ColorRange decoderRange,
    bool decoderKeepsHdrTransfer = true) {
  ColorDescription c = source.color;
  if (c.range != 0) {
    c.range = decoderRange == ColorRange::Full ? 2 : 1;
  }
  if (!decoderKeepsHdrTransfer && source.bitDepth > 8) {
    c.transfer = 2;
  }
  return c;
}

/**
 * `MediaFormat` KEY_COLOR_STANDARD value for a description, 0 when none fits.
 *
 * The public standards are (primaries, luminance coefficients) pairs: BT709 =
 * primaries 1 + matrix 1, BT601_PAL = primaries 5 + the BT.601 coefficients
 * (matrix 5 or 6, identical), BT601_NTSC = primaries 6 + the same
 * coefficients, BT2020 = primaries 9 + matrix 9 (non-constant luminance). An
 * encoder that is given a standard writes the whole pair into the stream
 * (VUI), so the key is set only where that pair is exactly what the source
 * declared in both fields. Otherwise no key is set, and the stream says
 * "unspecified" rather than something the source did not say:
 *  - a matrix without primaries (or primaries without a matrix): any standard
 *    would add the field the source left out;
 *  - primaries and matrix that disagree (BT.709 primaries with a BT.601
 *    matrix, say): the pair would contradict one of them;
 *  - values outside the four pairs (BT.470M, SMPTE 240M, constant-luminance
 *    BT.2020 = matrix 10, ...). `MediaFormat` documents no key for them; the
 *    framework's internal standard list has more, which an app cannot rely
 *    on.
 * The container (mp4 / mov `colr`, Matroska / WebM `Colour`) is written from
 * the description itself and always carries the exact source fields.
 */
inline int MediaCodecColorStandard(const ColorDescription& c) {
  const bool bt601Matrix = c.matrix == 5 || c.matrix == 6;
  if (c.primaries == 1 && c.matrix == 1) {
    return 1;  // COLOR_STANDARD_BT709
  }
  if (c.primaries == 5 && bt601Matrix) {
    return 2;  // COLOR_STANDARD_BT601_PAL
  }
  if (c.primaries == 6 && bt601Matrix) {
    return 4;  // COLOR_STANDARD_BT601_NTSC
  }
  if (c.primaries == 9 && c.matrix == 9) {
    return 6;  // COLOR_STANDARD_BT2020
  }
  return 0;
}

/** `MediaFormat` KEY_COLOR_TRANSFER value, 0 when none fits. */
inline int MediaCodecColorTransfer(const ColorDescription& c) {
  switch (c.transfer) {
    case 1:
    case 6:
    case 14:
    case 15:
      return 3;  // COLOR_TRANSFER_SDR_VIDEO
    case 8:
      return 1;  // COLOR_TRANSFER_LINEAR
    case 16:
      return 6;  // COLOR_TRANSFER_ST2084
    case 18:
      return 7;  // COLOR_TRANSFER_HLG
    default:
      return 0;
  }
}

/** `MediaFormat` KEY_COLOR_RANGE value, 0 when unspecified. */
inline int MediaCodecColorRange(const ColorDescription& c) {
  if (c.range == 2) {
    return 1;  // COLOR_RANGE_FULL
  }
  if (c.range == 1) {
    return 2;  // COLOR_RANGE_LIMITED
  }
  return 0;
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
