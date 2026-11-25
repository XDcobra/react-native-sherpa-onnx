#include "compose/DecoderBudget.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <thread>


namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

constexpr int kMaxDecoders = 16;
constexpr double kEps = 1e-9;

int64_t MemoryBudgetFor(int64_t ram) {
  const int64_t mb = 1024LL * 1024LL;
  const int64_t gb = 1024LL * mb;
  if (ram <= 0) return 384 * mb;
  if (ram <= 3 * gb) return 192 * mb;
  if (ram <= 6 * gb) return 384 * mb;
  if (ram <= 12 * gb) return 768 * mb;
  return 1536 * mb;
}

double LoadOf(const DecodeStream& s, const HardwareDecodeCapacity& c) {
  if (!c.present) return 2.0;  // no hardware decoder: never fits
  if (c.fps <= 0) return 1.0;  // unknown: one hardware decoder
  return std::max(1.0, s.fps) / c.fps;
}

std::string Describe(const DecodeStream& s) {
  char buf[96];
  std::snprintf(buf, sizeof(buf), "%s %dx%d@%.0f", s.codec.c_str(), s.width, s.height, s.fps);
  return buf;
}

}  // namespace

DecoderBudget& DecoderBudget::Instance() {
  static DecoderBudget inst;
  return inst;
}

void DecoderBudget::SetHardwareCapacity(HardwareCapacityFn fn) {
  std::lock_guard<std::mutex> lock(mu_);
  hw_ = std::move(fn);
}

void DecoderBudget::SetDevice(int64_t totalRamBytes, int cores) {
  std::lock_guard<std::mutex> lock(mu_);
  ram_ = totalRamBytes;
  cores_ = cores;
}

void DecoderBudget::ResetForTest() {
  std::lock_guard<std::mutex> lock(mu_);
  hw_ = nullptr;
  ram_ = 0;
  cores_ = 0;
  held_.clear();
}

int64_t DecoderBudget::RamLocked() const {
  // Unknown (not set by the platform): counted as a mid-range device.
  return ram_ > 0 ? ram_ : 6LL << 30;
}

int DecoderBudget::CoresLocked() const {
  if (cores_ > 0) return cores_;
  const unsigned n = std::thread::hardware_concurrency();
  return n == 0 ? 4 : static_cast<int>(n);
}

int64_t DecoderBudget::BytesPerDecoder(int width, int height) {
  // NV12 frames: about eight in the codec, three decoded ahead, and the RGBA
  // intermediate the renderer converts into (about three NV12 frames).
  const int64_t frame = static_cast<int64_t>(width) * height * 3 / 2;
  return frame * 14;
}

int DecoderBudget::SoftwareDecoders(int width, int height) const {
  std::lock_guard<std::mutex> lock(mu_);
  return SoftwareDecodersLocked(width, height);
}

int DecoderBudget::SoftwareDecodersLocked(int width, int height) const {
  const int64_t px = static_cast<int64_t>(width) * height;
  const int cores = CoresLocked();
  if (px <= 1280LL * 736) return std::max(1, cores / 4);
  if (px <= 1920LL * 1088) return 1;
  return 0;
}

int64_t DecoderBudget::MemoryBudgetBytes() const {
  std::lock_guard<std::mutex> lock(mu_);
  return MemoryBudgetFor(RamLocked());
}

HardwareDecodeCapacity DecoderBudget::CapacityLocked(const DecodeStream& s) const {
  if (hw_) return hw_(s);
  return {};
}

DecoderCount DecoderBudget::MaxConcurrent(const DecodeStream& stream) {
  std::lock_guard<std::mutex> lock(mu_);
  return MaxConcurrentLocked(stream);
}

DecoderCount DecoderBudget::MaxConcurrentLocked(const DecodeStream& stream) const {
  DecoderCount c;
  const HardwareDecodeCapacity cap = CapacityLocked(stream);
  const int64_t memBudget = MemoryBudgetFor(RamLocked());
  c.capacity = cap;
  if (cap.present) {
    const int byRate = cap.fps > 0
                           ? static_cast<int>(std::floor(cap.fps / std::max(1.0, stream.fps) + kEps))
                           : 1;
    c.hardware = std::max(0, std::min(cap.instances > 0 ? cap.instances : 1, byRate));
  }
  c.software = SoftwareDecodersLocked(stream.width, stream.height);
  c.bytesPerDecoder = BytesPerDecoder(stream.width, stream.height);
  c.memoryBudgetBytes = memBudget;
  c.byMemory = static_cast<int>(memBudget / std::max<int64_t>(1, c.bytesPerDecoder));
  const int total = c.hardware + c.software;
  c.max = std::min(total, c.byMemory);
  c.limitedBy = c.byMemory < total ? "memory" : "hardware+software";
  if (c.max < 1) {
    // One decoder always runs (as before compositions had several sources).
    c.max = 1;
    c.limitedBy = "minimum";
  }
  c.max = std::min(c.max, kMaxDecoders);
  return c;
}

Status DecoderBudget::Plan(const std::vector<SourceUse>& uses, DecoderPlan* plan,
                          const std::string& replacing) {
  std::lock_guard<std::mutex> lock(mu_);
  return PlanLocked(uses, plan, replacing);
}

Status DecoderBudget::PlanLocked(const std::vector<SourceUse>& uses, DecoderPlan* plan,
                                 const std::string& replacing) const {
  *plan = DecoderPlan();
  plan->tiers.assign(uses.size(), DecodeTier::Hardware);
  std::vector<HardwareDecodeCapacity> caps(uses.size());
  Held others;
  for (size_t i = 0; i < uses.size(); ++i) caps[i] = CapacityLocked(uses[i].stream);
  for (const auto& kv : held_) {
    if (!replacing.empty() && kv.first == replacing) continue;
    others.hwLoad += kv.second.hwLoad;
    others.hwCount += kv.second.hwCount;
    others.sw += kv.second.sw;
    others.bytes += kv.second.bytes;
  }
  const int64_t memBudget = MemoryBudgetFor(RamLocked());
  std::vector<size_t> order(uses.size());
  for (size_t i = 0; i < order.size(); ++i) order[i] = i;
  std::stable_sort(order.begin(), order.end(),
                   [&](size_t a, size_t b) { return uses[a].first < uses[b].first; });
  std::vector<size_t> active;
  double hwLoad = others.hwLoad;
  int hwCount = others.hwCount;
  int sw = others.sw;
  int64_t bytes = others.bytes;
  for (size_t idx : order) {
    const SourceUse& u = uses[idx];
    if (u.past <= u.first) continue;
    // Uses that ended free their decoders first.
    for (size_t j = active.size(); j-- > 0;) {
      const size_t a = active[j];
      if (uses[a].past <= u.first) {
        if (plan->tiers[a] == DecodeTier::Hardware) {
          hwLoad -= LoadOf(uses[a].stream, caps[a]);
          --hwCount;
        } else {
          --sw;
        }
        bytes -= BytesPerDecoder(uses[a].stream.width, uses[a].stream.height);
        active.erase(active.begin() + static_cast<long>(j));
      }
    }
    const double load = LoadOf(u.stream, caps[idx]);
    const int64_t b = BytesPerDecoder(u.stream.width, u.stream.height);
    const int instances = caps[idx].instances > 0 ? caps[idx].instances : 1;
    const bool memOk = bytes + b <= memBudget;
    if (memOk && caps[idx].present && hwLoad + load <= 1.0 + kEps && hwCount + 1 <= instances) {
      plan->tiers[idx] = DecodeTier::Hardware;
      hwLoad += load;
      ++hwCount;
    } else if (memOk && sw + 1 <= SoftwareDecodersLocked(u.stream.width, u.stream.height)) {
      plan->tiers[idx] = DecodeTier::Software;
      ++sw;
    } else {
      const int needed = static_cast<int>(active.size()) + 1;
      const DecoderCount max = MaxConcurrentLocked(u.stream);
      std::string msg = "the composition decodes " + std::to_string(needed) +
                        " videos at once (output frame " + std::to_string(u.first) + ", source " +
                        std::to_string(u.source) + " " + Describe(u.stream) +
                        "); this device runs " + std::to_string(max.max) +
                        " such decoders at once (getMaxConcurrentVideoDecoders: " +
                        std::to_string(max.hardware) + " hardware, " +
                        std::to_string(max.software) + " software, " +
                        std::to_string(max.byMemory) + " by memory)";
      if (others.hwCount + others.sw > 0) {
        msg += "; " + std::to_string(others.hwCount + others.sw) +
               " are held by another preview or export";
      }
      if (!memOk) msg += "; over the memory budget";
      return Status::Fail(kErrDecoderBudget, msg);
    }
    bytes += b;
    active.push_back(idx);
    plan->peakDecoders = std::max(plan->peakDecoders, static_cast<int>(active.size()));
    plan->peakHardwareLoad = std::max(plan->peakHardwareLoad, hwLoad - others.hwLoad);
    plan->peakSoftware = std::max(plan->peakSoftware, sw - others.sw);
    plan->peakBytes = std::max(plan->peakBytes, bytes - others.bytes);
  }
  return Status::Ok();
}

std::string DecoderCountJson(const DecodeStream& stream) {
  const DecoderCount c = DecoderBudget::Instance().MaxConcurrent(stream);
  char buf[640];
  std::snprintf(buf, sizeof(buf),
                "{\"max\":%d,\"hardware\":%d,\"software\":%d,\"byMemory\":%d,"
                "\"bytesPerDecoder\":%lld,\"memoryBudgetBytes\":%lld,\"limitedBy\":\"%s\","
                "\"capacity\":{\"present\":%s,\"instances\":%d,\"fps\":%.1f,\"source\":\"%s\"},"
                "\"stream\":{\"codec\":\"%s\",\"width\":%d,\"height\":%d,\"fps\":%.3f}}",
                c.max, c.hardware, c.software, c.byMemory,
                static_cast<long long>(c.bytesPerDecoder),
                static_cast<long long>(c.memoryBudgetBytes), c.limitedBy.c_str(),
                c.capacity.present ? "true" : "false", c.capacity.instances, c.capacity.fps,
                c.capacity.source.c_str(), stream.codec.c_str(), stream.width, stream.height,
                stream.fps);
  return buf;
}

void DecoderBudget::Reserve(const std::string& owner, const DecoderPlan& plan) {
  std::lock_guard<std::mutex> lock(mu_);
  ReserveLocked(owner, plan);
}

Status DecoderBudget::PlanAndReserve(const std::string& owner, const std::vector<SourceUse>& uses,
                                     DecoderPlan* plan) {
  std::lock_guard<std::mutex> lock(mu_);
  // The reservation replaces the owner's own, which does not count against it.
  Status st = PlanLocked(uses, plan, owner);
  if (!st.ok && uses.size() == 1) {
    // One decoder always runs: a lone source is counted even where the device
    // is over its budget (the codec arbiter decides what really opens), so
    // that the plans of other compositions see it.
    const SourceUse& u = uses[0];
    const HardwareDecodeCapacity cap = CapacityLocked(u.stream);
    *plan = DecoderPlan();
    plan->tiers.assign(1, cap.present ? DecodeTier::Hardware : DecodeTier::Software);
    plan->peakDecoders = 1;
    if (cap.present) {
      plan->peakHardwareLoad = LoadOf(u.stream, cap);
    } else {
      plan->peakSoftware = 1;
    }
    plan->peakBytes = BytesPerDecoder(u.stream.width, u.stream.height);
    st = Status::Ok();
  }
  if (!st.ok) return st;
  ReserveLocked(owner, *plan);
  return Status::Ok();
}

DecoderBudget::HeldTotals DecoderBudget::Totals() const {
  std::lock_guard<std::mutex> lock(mu_);
  HeldTotals t;
  t.owners = static_cast<int>(held_.size());
  for (const auto& kv : held_) {
    t.hardware += kv.second.hwCount;
    t.software += kv.second.sw;
    t.bytes += kv.second.bytes;
  }
  return t;
}

void DecoderBudget::ReserveLocked(const std::string& owner, const DecoderPlan& plan) {
  Held h;
  h.hwLoad = plan.peakHardwareLoad;
  h.sw = plan.peakSoftware;
  h.bytes = plan.peakBytes;
  int hw = 0;
  for (DecodeTier t : plan.tiers) hw += t == DecodeTier::Hardware ? 1 : 0;
  h.hwCount = std::min(hw, plan.peakDecoders);
  held_[owner] = h;
}

void DecoderBudget::Release(const std::string& owner) {
  std::lock_guard<std::mutex> lock(mu_);
  held_.erase(owner);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
