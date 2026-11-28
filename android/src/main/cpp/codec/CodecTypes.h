#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace sherpa_onnx {
namespace codec {

enum class Media { Video, Image, Audio };
enum class Direction { Decode, Encode };
enum class Use { Cpu, Display, Export };
enum class Tier { Hardware, Software, Unknown };
enum class Origin { Platform, Bundled };
enum class Policy { Hardware, Software, PreferHardware };
enum class RamClass { Low, Mid, High, VeryHigh };

enum class Reason {
  None,
  PoolFull,
  NotPresent,
  Disabled,
  OsTooOld,
  UnsupportedStream,
  ConfigureFailed,
  Reclaimed,
  InvalidSession,
  SwTooSlow
};

enum class ResourceClass {
  HwVideoDecodeCpu,
  HwVideoDecodeDisplay,
  HwVideoEncode,
  SwVideoDecode,
  SwVideoEncode,
  PlatformImageDecode
};

inline constexpr const char* kErrCodecInvalidArgument = "CODEC_INVALID_ARGUMENT";
/**
 * A decoder whose session the platform took away (VideoToolbox in the background:
 * `kVTInvalidSessionErr`). The status code of the open or decode, and the name of
 * `Reason::InvalidSession`.
 */
inline constexpr const char* kDecoderSessionLostCode = "invalid-session";
inline constexpr const char* kErrVideoSwDecoderDisabled =
    "VIDEO_SW_DECODER_DISABLED";
inline constexpr const char* kErrVideoSwEncoderDisabled =
    "VIDEO_SW_ENCODER_DISABLED";
inline constexpr const char* kErrImageSwDecoderUnavailable =
    "IMAGE_SW_DECODER_UNAVAILABLE";
inline constexpr const char* kErrImageHwDecoderUnavailable =
    "IMAGE_HW_DECODER_UNAVAILABLE";
inline constexpr const char* kErrImageSwEncoderUnavailable =
    "IMAGE_SW_ENCODER_UNAVAILABLE";
inline constexpr const char* kErrImageHwEncoderUnavailable =
    "IMAGE_HW_ENCODER_UNAVAILABLE";
inline constexpr const char* kErrImageWebpDisabled = "IMAGE_WEBP_DISABLED";
inline constexpr const char* kErrVideoDecoderUnavailable =
    "VIDEO_DECODER_UNAVAILABLE";
inline constexpr const char* kErrVideoDecoderBusy = "VIDEO_DECODER_BUSY";
inline constexpr const char* kErrVideoEncoderUnavailable =
    "VIDEO_ENCODER_UNAVAILABLE";
inline constexpr const char* kErrVideoEncoderBusy = "VIDEO_ENCODER_BUSY";
inline constexpr const char* kErrPreviewDecoderBusy =
    "VIDEO_PREVIEW_DECODER_BUSY";

inline constexpr double kDefaultMeasuredFps1080Low = 45.0;

/** Provider::rank of a platform software codec that ranks behind the bundled
 *  software decoder (the Google MediaCodec decoders on Android). */
inline constexpr int kRankLastResort = 100;
inline constexpr double kSwRealtimeMargin = 1.2;
inline constexpr int kRefWidth1080 = 1920;
inline constexpr int kRefHeight1080 = 1080;

struct Status {
  bool ok = true;
  std::string errorCode;
  std::string errorMessage;

  static Status Ok() { return {}; }
  static Status Fail(const char* code, std::string message) {
    Status s;
    s.ok = false;
    s.errorCode = code ? code : kErrCodecInvalidArgument;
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

struct StreamCaps {
  std::string codec;
  int width = 0;
  int height = 0;
  int profile = -1;
  int bitDepth = 8;
  double fps = 0;
  int64_t bitrate = 0;
  /**
   * The frames go to the compositor's GPU input stage (SurfaceTexture,
   * IOSurface, plane upload), which keeps 10 bits. The bit-depth check then
   * uses `ProviderCaps::maxBitDepthGpu`. False for today's CPU and display
   * sinks, whose rule is unchanged.
   */
  bool gpuInput = false;
};

struct ProviderCaps {
  int minW = 0;
  int minH = 0;
  int maxW = 0;
  int maxH = 0;
  int widthAlign = 1;
  int heightAlign = 1;
  int64_t maxBlocks = 0;
  int64_t blockW = 16;
  int64_t blockH = 16;
  std::vector<int> profiles;
  /** Highest bit depth the CPU / display sinks of this provider take. */
  int maxBitDepth = 8;
  /**
   * Highest bit depth for a `StreamCaps::gpuInput` request; 0 = `maxBitDepth`.
   * Android decoders set it from their listed profiles (`CodecProfiles.h`):
   * their CPU sink (an 8-bit `AImageReader`) keeps the 8-bit rule, while the
   * GPU input path takes what the decoder really decodes (HEVC Main10).
   * Android encoders set it from their profiles as well: the depth the
   * compositor's output (G4) can ask of them.
   */
  int maxBitDepthGpu = 0;
  /**
   * Android encoders: `FEATURE_HdrEditing` (API 33+). Only such an encoder
   * takes a 10-bit RGBA input Surface (RGBA1010102) and converts it to 10-bit
   * YUV; a Main10 encoder without it takes 10-bit only as P010 buffers.
   */
  bool hdrEditing = false;
  /**
   * Android encoders: `FEATURE_HlgEditing` (API 35+). Such an encoder takes a
   * 10-bit RGBA input Surface for HLG output even without `hdrEditing`.
   */
  bool hlgEditing = false;
  int maxInstancesHint = 0;
  double measuredFps1080Low = 0;
};

struct Provider {
  Media media = Media::Video;
  Direction dir = Direction::Decode;
  std::string codec;
  Tier tier = Tier::Unknown;
  Origin origin = Origin::Platform;
  std::string name;
  ProviderCaps caps;
  bool available = true;
  Reason unavailableReason = Reason::None;
  /**
   * The first OS version with this provider (`iOS 17.4`, `Android API 30`),
   * for a provider registered `Reason::OsTooOld`: the error names it.
   */
  std::string minOs;
  int rank = 0;
};

struct Attempt {
  std::string provider;
  Tier tier = Tier::Unknown;
  Origin origin = Origin::Platform;
  Reason reason = Reason::None;
  std::string code;
  /**
   * Which limit rejected the stream (`max-width 640>512`) or which OS the
   * provider needs (`h264 encode needs iOS 17.4`); may be empty.
   */
  std::string detail;
};

struct Decision {
  Tier tier = Tier::Unknown;
  Origin origin = Origin::Platform;
  std::string provider;
  bool fellBack = false;
  Reason fallbackReason = Reason::None;
  std::string fallbackCode;
  std::vector<Attempt> attempts;
};

struct Request {
  Media media = Media::Video;
  Direction dir = Direction::Decode;
  Use use = Use::Cpu;
  StreamCaps stream;
  Policy policy = Policy::PreferHardware;
  std::string ownerKey;
  /** > 0: wait up to this many ms for a busy pool slot (default fail-fast). */
  int waitMs = 0;
};

struct PlanStep {
  const Provider* provider = nullptr;
  ResourceClass resource = ResourceClass::HwVideoDecodeCpu;
};

struct Plan {
  std::vector<PlanStep> steps;
  std::vector<Attempt> skipped;
};

struct PolicyConfig {
  Policy videoDecode = Policy::PreferHardware;
  Policy videoDisplay = Policy::PreferHardware;
  Policy videoEncode = Policy::PreferHardware;
  Policy imageDecode = Policy::PreferHardware;
  Policy imageEncode = Policy::PreferHardware;
};

struct SlotSnap {
  ResourceClass resource = ResourceClass::HwVideoDecodeCpu;
  int max = 1;
  int inUse = 0;
  const char* source = "auto";
};

const char* MediaName(Media m);
const char* DirectionName(Direction d);
const char* UseName(Use u);
const char* TierName(Tier t);
const char* OriginName(Origin o);
const char* PolicyName(Policy p);
const char* ReasonName(Reason r);
const char* ResourceName(ResourceClass c);
const char* ResourceJsName(ResourceClass c);
const char* RamClassName(RamClass r);

std::optional<Policy> ParsePolicy(const std::string& s);
std::optional<ResourceClass> ParseResourceJs(const std::string& s);
ResourceClass ResourceFor(const Request& req, Tier tier);
const char* ErrorCodeFor(const Request& req, Reason reason, Tier attempted);
std::string EscapeJson(const std::string& s);
std::string DecisionToJson(const Decision& d);
/**
 * What an `os-too-old` provider needs: `h264 encode needs iOS 17.4` (`a newer
 * OS` when `minOs` is empty).
 */
std::string OsTooOldDetail(const std::string& codec, Direction dir,
                           const std::string& minOs);
/** `os-too-old: <provider> <OsTooOldDetail>`, the message of a gated backend. */
std::string OsTooOldMessage(const std::string& provider, const std::string& codec,
                            Direction dir, const std::string& minOs);
/**
 * The message of a request no provider took: the reason, then each provider
 * with what rejected it (`unsupported-stream: c2.android.hevc.encoder
 * max-width 640>512`, `os-too-old: vt.sw h264 encode needs iOS 17.4`).
 */
std::string EmptyPlanMessage(Reason reason, const std::vector<Attempt>& attempts);

}  // namespace codec
}  // namespace sherpa_onnx
