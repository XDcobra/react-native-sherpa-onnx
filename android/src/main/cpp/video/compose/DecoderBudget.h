#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/** One video stream a composition decodes (E24: the clip, a layer, a segment of another file). */
struct DecodeStream {
  /** "h264", "hevc", "vp9", "av1" (`VideoCodecName`). */
  std::string codec = "h264";
  int width = 1280;
  int height = 720;
  double fps = 30;
};

/**
 * What the platform says its hardware decoders do for one stream: the best
 * hardware decoder of the codec that takes the size, its instances and the
 * frame rate it sustains at that size (all instances together).
 *  - Android: `MediaCodecInfo` — `getMaxSupportedInstances`, and the rate from
 *    the vendor's measured rates (`getAchievableFrameRatesFor`), else the
 *    performance points, else the declared block rate.
 *  - Apple: VideoToolbox has no such API; a table by RAM.
 * `fps` 0: unknown (one hardware decoder is assumed).
 */
struct HardwareDecodeCapacity {
  bool present = false;
  int instances = 0;
  double fps = 0;
  /** Which number `fps` came from: "measured", "performance-point", "declared", "ram-table". */
  std::string source;
};

using HardwareCapacityFn = std::function<HardwareDecodeCapacity(const DecodeStream&)>;

/** How many decoders of a stream the device runs at once, and why. */
struct DecoderCount {
  int max = 1;
  int hardware = 0;
  int software = 0;
  int byMemory = 0;
  /** Bytes one decoder of the stream holds (codec buffers, decode-ahead, intermediate). */
  int64_t bytesPerDecoder = 0;
  int64_t memoryBudgetBytes = 0;
  HardwareDecodeCapacity capacity;
  /** "hardware+software", "memory", "minimum". */
  std::string limitedBy;
};

/** Where one source of a composition decodes. */
enum class DecodeTier { Hardware, Software };

/** One video source of a composition and the output frames it is decoded for. */
struct SourceUse {
  int source = 0;
  DecodeStream stream;
  /** Output frames `[first, past)` its decoder is open (its use, opened ahead). */
  int64_t first = 0;
  int64_t past = 0;
};

/** What a composition's sources were given, and what it holds at its peak. */
struct DecoderPlan {
  /** Per `SourceUse` (same order). */
  std::vector<DecodeTier> tiers;
  int peakDecoders = 0;
  double peakHardwareLoad = 0;
  int peakSoftware = 0;
  int64_t peakBytes = 0;
};

/**
 * E24: the one budget every composition with more than one video source
 * decodes under (export, stills, thumbnails, preview). The codec arbiter keeps
 * one lease per class for the whole composition (its sources share the
 * owner); this budget decides how many decoders that is and which are
 * hardware:
 *  - hardware while the summed load (each stream's fps over the rate the
 *    hardware sustains at its size) stays <= 1 and the instances last;
 *  - then software (FFmpeg), at most `SoftwareDecoders` of that size;
 *  - all of it within a memory budget by RAM class.
 * A composition that needs more at once fails before its first decoder opens,
 * with `VIDEO_DECODER_BUDGET_EXCEEDED` naming what it needs and the limit.
 * Compositions running at the same time (a preview and an export) share the
 * budget through their reservations.
 */
class DecoderBudget {
 public:
  static DecoderBudget& Instance();

  /** The platform's hardware numbers (Android JNI, Apple table); null = none known. */
  void SetHardwareCapacity(HardwareCapacityFn fn);
  /**
   * Total RAM and CPU cores, set by the platform's init (0 = unknown: 6 GB, the
   * system's core count). Tests set them.
   */
  void SetDevice(int64_t totalRamBytes, int cores);
  /** Back to the platform defaults; drops reservations (tests). */
  void ResetForTest();

  /** `getMaxConcurrentVideoDecoders`: decoders of `stream` the device runs at once. */
  DecoderCount MaxConcurrent(const DecodeStream& stream);

  /**
   * Assigns a tier to every use (in order of `first`; a use frees its decoder
   * at `past`) against the device minus what other compositions reserved.
   * `replacing`: an owner whose reservation the plan takes over (a preview's
   * new composition while the old one still plays), not counted.
   * Fails with `VIDEO_DECODER_BUDGET_EXCEEDED`.
   */
  Status Plan(const std::vector<SourceUse>& uses, DecoderPlan* plan,
              const std::string& replacing = std::string());

  /** Holds a plan's peak for `owner` until `Release` (one per owner; again = replace). */
  void Reserve(const std::string& owner, const DecoderPlan& plan);
  /**
   * `Plan` and `Reserve` under one lock: two compositions planned at the same
   * time cannot both take the last decoders. The owner's own reservation is
   * replaced (not counted). A single use never fails (one decoder always
   * runs): it is reserved even over the budget, so that the plans of other
   * compositions count it.
   */
  Status PlanAndReserve(const std::string& owner, const std::vector<SourceUse>& uses,
                        DecoderPlan* plan);
  void Release(const std::string& owner);

  /** What every reservation holds together (readouts, tests). */
  struct HeldTotals {
    int owners = 0;
    int hardware = 0;
    int software = 0;
    int64_t bytes = 0;
    int decoders() const { return hardware + software; }
  };
  HeldTotals Totals() const;

  /** Bytes one decoder of a w x h stream is counted with. */
  static int64_t BytesPerDecoder(int width, int height);
  /** Software decoders of that size at once (FFmpeg, by cores). */
  int SoftwareDecoders(int width, int height) const;
  int64_t MemoryBudgetBytes() const;

 private:
  DecoderBudget() = default;
  HardwareDecodeCapacity CapacityLocked(const DecodeStream& s) const;
  int SoftwareDecodersLocked(int width, int height) const;
  DecoderCount MaxConcurrentLocked(const DecodeStream& stream) const;
  Status PlanLocked(const std::vector<SourceUse>& uses, DecoderPlan* plan,
                    const std::string& replacing) const;
  void ReserveLocked(const std::string& owner, const DecoderPlan& plan);
  int64_t RamLocked() const;
  int CoresLocked() const;

  mutable std::mutex mu_;
  HardwareCapacityFn hw_;
  int64_t ram_ = 0;
  int cores_ = 0;
  struct Held {
    double hwLoad = 0;
    int hwCount = 0;
    int sw = 0;
    int64_t bytes = 0;
  };
  std::map<std::string, Held> held_;
};

/**
 * `getMaxConcurrentVideoDecoders` for the bridges: `DecoderBudget::MaxConcurrent`
 * of the stream as JSON (`max`, `hardware`, `software`, `byMemory`,
 * `bytesPerDecoder`, `memoryBudgetBytes`, `limitedBy`, `capacity { present,
 * instances, fps, source }`, the stream).
 */
std::string DecoderCountJson(const DecodeStream& stream);

/** RAII reservation of a composition's decoders. */
class DecoderReservation {
 public:
  DecoderReservation() = default;
  DecoderReservation(const DecoderReservation&) = delete;
  DecoderReservation& operator=(const DecoderReservation&) = delete;
  ~DecoderReservation() { Reset(); }
  void Hold(const std::string& owner, const DecoderPlan& plan) {
    Reset();
    owner_ = owner;
    DecoderBudget::Instance().Reserve(owner, plan);
  }
  /** `PlanAndReserve`: nothing is held when the plan fails. */
  Status PlanAndHold(const std::string& owner, const std::vector<SourceUse>& uses,
                     DecoderPlan* plan) {
    Reset();
    Status st = DecoderBudget::Instance().PlanAndReserve(owner, uses, plan);
    if (st.ok) owner_ = owner;
    return st;
  }
  void Reset() {
    if (!owner_.empty()) DecoderBudget::Instance().Release(owner_);
    owner_.clear();
  }

 private:
  std::string owner_;
};

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
