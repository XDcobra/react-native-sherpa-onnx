#include "core/Timeline.h"

#include <algorithm>
#include <cstdlib>
#include <numeric>

namespace sherpa_onnx {
namespace video {

namespace {
constexpr int64_t kDefaultFrameUs = 33333;
// Deep enough for the reorder of a B-frame stream.
constexpr int64_t kRecentFrames = 8;
}  // namespace

void Timeline::Reserve(size_t n) {
  std::lock_guard<std::mutex> lock(mu_);
  samples_.reserve(n);
  if (!immutable_) {
    decodeToPres_.reserve(n);
    presToDecode_.reserve(n);
  }
}

void Timeline::Append(const SampleEntry& sample) {
  std::lock_guard<std::mutex> lock(mu_);
  if (immutable_) {
    return;
  }
  const int64_t d = CountLocked();
  samples_.push_back(sample);
  // Its presentation position: after every frame with a pts <= its own, so
  // frames with the same pts keep the order they came in.
  auto at = std::upper_bound(
      presToDecode_.begin(), presToDecode_.end(), sample.ptsUs,
      [this](int64_t pts, int64_t dec) {
        return pts < samples_[static_cast<size_t>(dec)].ptsUs;
      });
  const auto p = static_cast<size_t>(at - presToDecode_.begin());
  presToDecode_.insert(at, d);
  decodeToPres_.push_back(static_cast<int64_t>(p));
  // The frames presented after it moved one index up (a late B-frame: a few
  // at the tail).
  for (size_t i = p + 1; i < presToDecode_.size(); ++i) {
    decodeToPres_[static_cast<size_t>(presToDecode_[i])] = static_cast<int64_t>(i);
  }
  ++generation_;
}

void Timeline::AssignImmutable(std::vector<SampleEntry> presentationOrdered) {
  std::lock_guard<std::mutex> lock(mu_);
  samples_ = std::move(presentationOrdered);
  immutable_ = true;
  ++generation_;
  // Decode order follows the dts (equal dts: presentation order).
  const size_t n = samples_.size();
  decodeToPres_.resize(n);
  std::iota(decodeToPres_.begin(), decodeToPres_.end(), 0);
  std::stable_sort(decodeToPres_.begin(), decodeToPres_.end(),
                   [this](int64_t a, int64_t b) {
                     return samples_[static_cast<size_t>(a)].dtsUs <
                            samples_[static_cast<size_t>(b)].dtsUs;
                   });
  presToDecode_.resize(n);
  for (size_t d = 0; d < n; ++d) {
    presToDecode_[static_cast<size_t>(decodeToPres_[d])] = static_cast<int64_t>(d);
  }
}

void Timeline::SetNominalFrameIntervalUs(int64_t us) {
  std::lock_guard<std::mutex> lock(mu_);
  nominalFrameUs_ = us > 0 ? us : 0;
}

int64_t Timeline::frameCount() const {
  std::lock_guard<std::mutex> lock(mu_);
  return CountLocked();
}

uint64_t Timeline::generation() const {
  std::lock_guard<std::mutex> lock(mu_);
  return generation_;
}

const SampleEntry& Timeline::AtLocked(int64_t i) const {
  const auto p = static_cast<size_t>(i);
  return immutable_ ? samples_[p]
                    : samples_[static_cast<size_t>(presToDecode_[p])];
}

int64_t Timeline::DecodeOfLocked(int64_t presentationIndex) const {
  if (presentationIndex < 0 || presentationIndex >= CountLocked()) {
    return -1;
  }
  return presToDecode_[static_cast<size_t>(presentationIndex)];
}

Status Timeline::Get(int64_t presentationIndex, SampleEntry* out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (out == nullptr || presentationIndex < 0 ||
      presentationIndex >= CountLocked()) {
    return Status::Fail(kErrFrameOutOfRange, "timeline index");
  }
  *out = AtLocked(presentationIndex);
  return Status::Ok();
}

int64_t Timeline::CoveringLocked(int64_t tUs) const {
  const int64_t n = CountLocked();
  if (n == 0) {
    return -1;
  }
  if (tUs < AtLocked(0).ptsUs) {
    return 0;
  }
  int64_t lo = 0;
  int64_t hi = n - 1;
  while (lo < hi) {
    const int64_t mid = lo + (hi - lo + 1) / 2;
    if (AtLocked(mid).ptsUs <= tUs) {
      lo = mid;
    } else {
      hi = mid - 1;
    }
  }
  return lo;
}

int64_t Timeline::SampleAtPts(int64_t tUs) const {
  std::lock_guard<std::mutex> lock(mu_);
  return CoveringLocked(tUs);
}

int64_t Timeline::LastFrameDurLocked() const {
  const int64_t n = CountLocked();
  if (immutable_) {
    if (n >= 2) {
      const int64_t d = AtLocked(n - 1).ptsUs - AtLocked(n - 2).ptsUs;
      if (d > 0) {
        return d;
      }
    }
    return kDefaultFrameUs;
  }
  int64_t step = 0;
  for (int64_t i = std::max<int64_t>(1, n - kRecentFrames + 1); i < n; ++i) {
    const int64_t d = AtLocked(i).ptsUs - AtLocked(i - 1).ptsUs;
    if (d > 0 && (step == 0 || d < step)) {
      step = d;
    }
  }
  // The stream's own frame rate bounds it: the first frames of a B-frame
  // stream have no step of one frame yet, and after a gap in the picture the
  // step before the newest frame is the gap.
  if (nominalFrameUs_ > 0 && (step == 0 || nominalFrameUs_ < step)) {
    step = nominalFrameUs_;
  }
  return step > 0 ? step : kDefaultFrameUs;
}

int64_t Timeline::FirstAtOrAfterMidLocked(int64_t tUs) const {
  const int64_t n = CountLocked();
  if (n == 0) {
    return 0;
  }
  const int64_t lastDur = LastFrameDurLocked();
  // Midpoint doubled, so odd durations need no rounding.
  auto mid2 = [&](int64_t i) {
    const int64_t pts = AtLocked(i).ptsUs;
    const int64_t dur = i + 1 < n ? AtLocked(i + 1).ptsUs - pts : lastDur;
    return 2 * pts + dur;
  };
  int64_t lo = 0;
  int64_t hi = n;
  while (lo < hi) {
    const int64_t mid = lo + (hi - lo) / 2;
    if (mid2(mid) >= 2 * tUs) {
      hi = mid;
    } else {
      lo = mid + 1;
    }
  }
  return lo;
}

int64_t Timeline::FirstSampleAtOrAfterMid(int64_t tUs) const {
  std::lock_guard<std::mutex> lock(mu_);
  return FirstAtOrAfterMidLocked(tUs);
}

int64_t Timeline::NeighborLocked(int64_t tUs, int dir, bool* atEdge) const {
  if (atEdge) {
    *atEdge = false;
  }
  const int64_t at = CoveringLocked(tUs);
  if (at < 0) {
    if (atEdge) {
      *atEdge = true;
    }
    return -1;
  }
  const int64_t next = at + (dir < 0 ? -1 : 1);
  if (next < 0 || next >= CountLocked()) {
    if (atEdge) {
      *atEdge = true;
    }
    return at;
  }
  return next;
}

int64_t Timeline::NeighborSample(int64_t tUs, int dir, bool* atEdge) const {
  std::lock_guard<std::mutex> lock(mu_);
  return NeighborLocked(tUs, dir, atEdge);
}

bool Timeline::NeighborPts(int64_t tUs, int dir, int64_t* ptsUs,
                           bool* atEdge) const {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t i = NeighborLocked(tUs, dir, atEdge);
  if (i < 0) {
    return false;
  }
  if (ptsUs) *ptsUs = AtLocked(i).ptsUs;
  return true;
}

int64_t Timeline::KeyAtOrBeforeLocked(int64_t i) const {
  const int64_t n = CountLocked();
  if (n == 0) {
    return -1;
  }
  i = std::min(std::max<int64_t>(i, 0), n - 1);
  for (; i >= 0; --i) {
    if (AtLocked(i).flags & kSampleKey) {
      return i;
    }
  }
  return 0;
}

int64_t Timeline::KeyframeAtOrBefore(int64_t sampleIdx) const {
  std::lock_guard<std::mutex> lock(mu_);
  return KeyAtOrBeforeLocked(sampleIdx);
}

int64_t Timeline::ClosestKeyLocked(int64_t tUs) const {
  const int64_t at = CoveringLocked(tUs);
  if (at < 0) {
    return -1;
  }
  const int64_t before = KeyAtOrBeforeLocked(at);
  int64_t after = -1;
  for (int64_t i = at + 1; i < CountLocked(); ++i) {
    if (AtLocked(i).flags & kSampleKey) {
      after = i;
      break;
    }
  }
  if (after < 0) {
    return before;
  }
  const int64_t dBefore = std::llabs(tUs - AtLocked(before).ptsUs);
  const int64_t dAfter = std::llabs(AtLocked(after).ptsUs - tUs);
  return dAfter < dBefore ? after : before;
}

int64_t Timeline::ClosestKeyframe(int64_t tUs) const {
  std::lock_guard<std::mutex> lock(mu_);
  return ClosestKeyLocked(tUs);
}

std::vector<int64_t> Timeline::KeyframeTimes(int64_t fromUs, int64_t toUs,
                                             size_t maxCount) const {
  std::vector<int64_t> out;
  std::lock_guard<std::mutex> lock(mu_);
  for (int64_t i = 0; i < CountLocked(); ++i) {
    const SampleEntry& s = AtLocked(i);
    if ((s.flags & kSampleKey) == 0) {
      continue;
    }
    if (s.ptsUs < fromUs) {
      continue;
    }
    if (s.ptsUs > toUs) {
      break;
    }
    out.push_back(s.ptsUs);
    if (maxCount > 0 && out.size() >= maxCount) {
      break;
    }
  }
  return out;
}

int64_t Timeline::startUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  return CountLocked() == 0 ? 0 : AtLocked(0).ptsUs;
}

int64_t Timeline::endUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t n = CountLocked();
  if (n == 0) {
    return 0;
  }
  return AtLocked(n - 1).ptsUs + LastFrameDurLocked();
}

int64_t Timeline::PresentationOfDecode(int64_t decodeIndex) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (decodeIndex < 0 || decodeIndex >= CountLocked()) {
    return -1;
  }
  return decodeToPres_[static_cast<size_t>(decodeIndex)];
}

int64_t Timeline::DecodeIndexOf(int64_t presentationIndex) const {
  std::lock_guard<std::mutex> lock(mu_);
  return DecodeOfLocked(presentationIndex);
}

void Timeline::FillLocked(int64_t i, Located* out) const {
  const SampleEntry& s = AtLocked(i);
  out->index = i;
  out->ptsUs = s.ptsUs;
  out->flags = s.flags;
  out->decodeIndex = DecodeOfLocked(i);
  out->keyIndex = KeyAtOrBeforeLocked(i);
  out->keyPtsUs = AtLocked(out->keyIndex).ptsUs;
  out->keyDecodeIndex = DecodeOfLocked(out->keyIndex);
}

bool Timeline::Locate(int64_t tUs, Pick pick, Located* out) const {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t n = CountLocked();
  if (n == 0 || out == nullptr) {
    return false;
  }
  int64_t i = -1;
  switch (pick) {
    case Pick::Covering:
      i = CoveringLocked(tUs);
      break;
    case Pick::Nearest:
      i = std::min(FirstAtOrAfterMidLocked(tUs), n - 1);
      break;
    case Pick::KeyframeAtOrBefore:
      i = KeyAtOrBeforeLocked(CoveringLocked(tUs));
      break;
    case Pick::ClosestKeyframe:
      i = ClosestKeyLocked(tUs);
      break;
  }
  if (i < 0 || i >= n) {
    return false;
  }
  FillLocked(i, out);
  return true;
}

bool Timeline::LocateIndex(int64_t presentationIndex, Located* out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (out == nullptr || presentationIndex < 0 ||
      presentationIndex >= CountLocked()) {
    return false;
  }
  FillLocked(presentationIndex, out);
  return true;
}

bool Timeline::CoveringFrame(int64_t tUs, int64_t* presentationIndex,
                             int64_t* ptsUs) const {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t i = CoveringLocked(tUs);
  if (i < 0) {
    return false;
  }
  if (presentationIndex) *presentationIndex = i;
  if (ptsUs) *ptsUs = AtLocked(i).ptsUs;
  return true;
}

}  // namespace video
}  // namespace sherpa_onnx
