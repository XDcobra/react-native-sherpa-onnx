#include "codec/CodecPolicy.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <sstream>

#include "codec/CodecCaps.h"
#include "codec/CodecLog.h"

namespace sherpa_onnx {
namespace codec {
namespace {

// Tier::Unknown (iOS < 17 VideoToolbox: the OS picks the unit, no strict request) is hardware-class.
bool IsHw(const Provider& p) { return p.tier != Tier::Software; }
bool IsSw(const Provider& p) { return p.tier == Tier::Software; }

/**
 * Order within one tier. Platform providers come first, except a platform
 * software codec ranked `kRankLastResort` (the Google MediaCodec codecs on
 * Android) when `demoteLastResort` is set: software video decode or encode
 * means the bundled FFmpeg codec, and those codecs only come behind it. The
 * decoders reject streams FFmpeg handles (10-bit HEVC, tiny frames) and may
 * accept packets without ever emitting a frame; the Google VP9 encoder writes
 * no colour space into the bitstream (libvpx via FFmpeg does). The preview
 * (Use::Display) follows the same
 * order: its renderer can draw bundled-decoder frames, so it has no reason to
 * keep the Google codecs ahead of FFmpeg.
 */
int Group(const Provider* p, bool demoteLastResort) {
  if (demoteLastResort && p->tier == Tier::Software &&
      p->rank >= kRankLastResort) {
    return 2;
  }
  return p->origin == Origin::Platform ? 0 : 1;
}

bool StartsWithNoCase(const std::string& s, const char* prefix) {
  const size_t n = std::char_traits<char>::length(prefix);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; ++i) {
    if (std::tolower(static_cast<unsigned char>(s[i])) != prefix[i]) {
      return false;
    }
  }
  return true;
}

bool EndsWithNoCase(const std::string& s, const char* suffix) {
  const size_t n = std::char_traits<char>::length(suffix);
  if (s.size() < n) return false;
  for (size_t i = 0; i < n; ++i) {
    if (std::tolower(static_cast<unsigned char>(s[s.size() - n + i])) !=
        suffix[i]) {
      return false;
    }
  }
  return true;
}

/**
 * Tie-break between platform codecs of the same tier, origin and rank. Codec2
 * (`c2.*`) comes before the legacy OMX names (`OMX.*`): Google recommends
 * Codec2 and vendors are free to drop OMX. On many devices both names are the
 * same component (MediaTek lists `c2.mtk.avc.decoder` and
 * `OMX.MTK.VIDEO.DECODER.AVC`), so the second one stays as the next candidate
 * for a device where only the first fails to open. The secure variants
 * (`*.secure`, protected content) come after both: they are limited in size
 * and instances and are not meant for plain decode.
 */
int NameClass(const Provider* p) {
  const int secure = EndsWithNoCase(p->name, ".secure") ? 2 : 0;
  return secure + (StartsWithNoCase(p->name, "c2.") ? 0 : 1);
}

bool Prefer(const Provider* a, const Provider* b, bool demoteLastResort) {
  const int ga = Group(a, demoteLastResort);
  const int gb = Group(b, demoteLastResort);
  if (ga != gb) return ga < gb;
  if (a->rank != b->rank) return a->rank < b->rank;
  const int ca = NameClass(a);
  const int cb = NameClass(b);
  if (ca != cb) return ca < cb;
  return a->name < b->name;
}

Attempt SkipOf(const Provider& p, Reason reason, const Request& req) {
  Attempt a;
  a.provider = p.name;
  a.tier = p.tier;
  a.origin = p.origin;
  a.reason = reason;
  a.code = ErrorCodeFor(req, reason, p.tier);
  return a;
}

bool TooSlowForDisplay(const Provider& p, const Request& req) {
  if (req.use != Use::Display || p.tier != Tier::Software) return false;
  const double scaled = ScaledFps1080(p.caps, req.stream);
  if (scaled <= 0 || req.stream.fps <= 0) {
    CODEC_LOGI("codec.plan sw-display allowed (unknown fps) provider=%s",
               p.name.c_str());
    return false;
  }
  return scaled < kSwRealtimeMargin * req.stream.fps;
}

void AppendTier(std::vector<const Provider*> candidates, bool wantHw,
                const Request& req, Plan* plan) {
  std::vector<const Provider*> picked;
  for (const Provider* p : candidates) {
    if (!p) continue;
    if (wantHw && !IsHw(*p)) continue;
    if (!wantHw && !IsSw(*p)) continue;
    if (!p->available) {
      Attempt skip =
          SkipOf(*p,
                 p->unavailableReason == Reason::None ? Reason::NotPresent
                                                      : p->unavailableReason,
                 req);
      if (skip.reason == Reason::OsTooOld) {
        skip.detail = OsTooOldDetail(p->codec, p->dir, p->minOs);
      }
      plan->skipped.push_back(std::move(skip));
      continue;
    }
    std::string why;
    if (!StreamFits(p->caps, req.stream, &why)) {
      Attempt skip = SkipOf(*p, Reason::UnsupportedStream, req);
      skip.detail = DescribeStreamMisfit(p->caps, req.stream, why);
      plan->skipped.push_back(std::move(skip));
      continue;
    }
    if (TooSlowForDisplay(*p, req)) {
      plan->skipped.push_back(SkipOf(*p, Reason::SwTooSlow, req));
      continue;
    }
    picked.push_back(p);
  }
  const bool demoteLastResort = req.media == Media::Video;
  std::sort(picked.begin(), picked.end(),
            [demoteLastResort](const Provider* a, const Provider* b) {
              return Prefer(a, b, demoteLastResort);
            });
  for (const Provider* p : picked) {
    PlanStep step;
    step.provider = p;
    step.resource = ResourceFor(req, p->tier);
    plan->steps.push_back(step);
  }
}

}  // namespace

double ScaledFps1080(const ProviderCaps& caps, const StreamCaps& stream) {
  if (caps.measuredFps1080Low <= 0) return 0;
  if (stream.width <= 0 || stream.height <= 0) return caps.measuredFps1080Low;
  const double area =
      static_cast<double>(stream.width) * static_cast<double>(stream.height);
  const double ref =
      static_cast<double>(kRefWidth1080) * static_cast<double>(kRefHeight1080);
  return caps.measuredFps1080Low * (ref / area);
}

Policy ResolvePolicy(std::optional<Policy> operation,
                     std::optional<Policy> buffer,
                     std::optional<Policy> global, Policy sdkDefault) {
  if (operation) return *operation;
  if (buffer) return *buffer;
  if (global) return *global;
  return sdkDefault;
}

Plan MakePlan(const Request& req, const CodecCatalog& catalog) {
  Plan plan;
  auto found = catalog.Find(req.media, req.dir, req.stream.codec);
  const bool wantHw =
      req.policy == Policy::Hardware || req.policy == Policy::PreferHardware;
  const bool wantSw =
      req.policy == Policy::Software || req.policy == Policy::PreferHardware;
  if (wantHw) AppendTier(found, true, req, &plan);
  if (wantSw) AppendTier(found, false, req, &plan);

  std::ostringstream steps;
  for (size_t i = 0; i < plan.steps.size(); ++i) {
    if (i) steps << ",";
    steps << plan.steps[i].provider->name;
  }
  std::ostringstream skipped;
  for (size_t i = 0; i < plan.skipped.size(); ++i) {
    if (i) skipped << ",";
    skipped << plan.skipped[i].provider << ":" << ReasonName(plan.skipped[i].reason);
    if (!plan.skipped[i].detail.empty()) {
      skipped << "(" << plan.skipped[i].detail << ")";
    }
  }
  const bool swNone = wantSw && std::none_of(
      plan.steps.begin(), plan.steps.end(),
      [](const PlanStep& s) { return s.provider && IsSw(*s.provider); });
  CODEC_LOGI(
      "codec.plan owner=%s use=%s policy=%s steps=%s skipped=%s%s",
      req.ownerKey.c_str(), UseName(req.use), PolicyName(req.policy),
      steps.str().c_str(), skipped.str().c_str(),
      swNone && wantSw ? " sw=none" : "");
  return plan;
}

}  // namespace codec
}  // namespace sherpa_onnx
