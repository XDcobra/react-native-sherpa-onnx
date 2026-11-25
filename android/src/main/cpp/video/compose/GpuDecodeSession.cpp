#include "compose/GpuDecodeSession.h"

#include <string>
#include <vector>

#include "VideoLog.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {
constexpr int64_t kWaitUs = 20000;
}  // namespace

GpuDecodeSession::GpuDecodeSession(PacketSource* source, const Timeline* timeline,
                                   std::shared_ptr<DecoderBackend> decoder, FrameBinder binder)
    : GpuDecodeSession(source, timeline, std::move(decoder), std::move(binder), Options()) {}

GpuDecodeSession::GpuDecodeSession(PacketSource* source, const Timeline* timeline,
                                   std::shared_ptr<DecoderBackend> decoder, FrameBinder binder,
                                   Options options)
    : source_(source),
      timeline_(timeline),
      decoder_(std::move(decoder)),
      binder_(std::move(binder)),
      options_(options) {}

GpuDecodeSession::~GpuDecodeSession() {
  // Unbound frames go back to the decoder before it closes.
  ahead_.clear();
}

Status GpuDecodeSession::Open() {
  if (opened_) return Status::Ok();
  if (source_ == nullptr || timeline_ == nullptr || decoder_ == nullptr || !binder_) {
    return Status::Fail(kErrInvalidArgument, "GpuDecodeSession");
  }
  auto st = decoder_->Configure(source_->track());
  if (st.ok) opened_ = true;
  return st;
}

int64_t GpuDecodeSession::PresentationOf(const DecodedRawFrame& f) const {
  if (f.presentationIndex >= 0) return f.presentationIndex;
  return timeline_->SampleAtPts(f.ptsUs);
}

Status GpuDecodeSession::Seek(int64_t pres) {
  ahead_.clear();
  auto st = decoder_->Flush();
  if (!st.ok) return st;
  keyPres_ = timeline_->KeyframeAtOrBefore(pres);
  lastSubmitted_ = timeline_->DecodeIndexOf(keyPres_) - 1;
  lastAcquired_ = -1;
  ended_ = false;
  started_ = true;
  ++seeks_;
  VIDEO_LOGI("video.gpu seek target=%lld key=%lld", static_cast<long long>(pres),
             static_cast<long long>(keyPres_));
  return Status::Ok();
}

void GpuDecodeSession::Collect(int64_t target) {
  DecodedRawFrame f;
  while (decoder_->Receive(&f)) {
    ++decoded_;
    const int64_t p = PresentationOf(f);
    if (p < target || p < 0) {
      ++dropped_;  // released with `f`
    } else {
      ahead_[p] = std::move(f);
    }
    f = DecodedRawFrame();
  }
}

bool GpuDecodeSession::Take(int64_t pres, DecodedRawFrame* out) {
  // Frames behind the target are not needed any more.
  while (!ahead_.empty() && ahead_.begin()->first < pres) {
    ahead_.erase(ahead_.begin());
    ++dropped_;
  }
  auto it = ahead_.find(pres);
  if (it == ahead_.end()) return false;
  *out = std::move(it->second);
  ahead_.erase(it);
  return true;
}

bool GpuDecodeSession::NeedsSeek(int64_t pres) const {
  // A seek unless the decoder is positioned to reach `pres` going forward.
  const int64_t key = timeline_->KeyframeAtOrBefore(pres);
  bool seek = !started_ || pres <= lastAcquired_;
  if (!seek && ahead_.count(pres) == 0) {
    // The frame was decoded and dropped already, or the next GOP starts
    // beyond what was fed: jumping there beats decoding the gap.
    const bool passed = !ahead_.empty() && ahead_.begin()->first > pres;
    const bool farAhead = key > keyPres_ && timeline_->DecodeIndexOf(key) > lastSubmitted_ + 1;
    seek = passed || farAhead;
  }
  return seek;
}

Result<FrameBinding> GpuDecodeSession::Acquire(int64_t pres) {
  Result<FrameBinding> r;
  if (Cancelled()) {
    r.status = Status::Fail(kErrCancelled, "decode cancelled");
    return r;
  }
  r.status = Open();
  if (!r.ok()) return r;
  const int64_t n = timeline_->frameCount();
  if (pres < 0 || pres >= n) {
    r.status = Status::Fail(kErrFrameOutOfRange, "frame " + std::to_string(pres));
    return r;
  }
  if (NeedsSeek(pres)) {
    r.status = Seek(pres);
    if (!r.ok()) return r;
  }
  int waits = 0;
  for (;;) {
    if (Cancelled()) {
      r.status = Status::Fail(kErrCancelled, "decode cancelled");
      return r;
    }
    Collect(pres);
    DecodedRawFrame frame;
    if (Take(pres, &frame)) {
      auto bound = binder_(std::move(frame));
      if (bound.ok()) {
        lastAcquired_ = pres;
      } else if (bound.status.errorCode == kErrTryAgain) {
        // The binder left the frame as it was (its previous image is still
        // in flight): keep it for the next call.
        ahead_[pres] = std::move(frame);
      }
      return bound;
    }
    if (!ended_) {
      const int64_t next = lastSubmitted_ + 1;
      if (next >= n) {
        r.status = decoder_->SignalEnd();
        if (!r.ok()) return r;
        ended_ = true;
        continue;
      }
      EncodedPacket pkt;
      r.status = source_->ReadPacket(next, &pkt);
      if (!r.ok()) return r;
      const Status st = decoder_->Submit(pkt);
      if (st.ok) {
        lastSubmitted_ = next;
        continue;
      }
      if (st.errorCode != kErrTryAgain) {
        r.status = st;
        return r;
      }
    }
    // Input full or end signalled: wait for output.
    DecodedRawFrame f;
    if (decoder_->ReceiveWait(&f, kWaitUs)) {
      ++decoded_;
      const int64_t p = PresentationOf(f);
      if (p < pres || p < 0) {
        ++dropped_;
      } else {
        ahead_[p] = std::move(f);
      }
      continue;
    }
    if (++waits > options_.maxWaits) {
      r.status = Status::Fail(kErrDecodeFailed,
                              "no decoded frame " + std::to_string(pres) + " after " +
                                  std::to_string(decoder_->submitCount()) + " packets");
      return r;
    }
  }
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
