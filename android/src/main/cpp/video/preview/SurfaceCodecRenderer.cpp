#include "preview/SurfaceCodecRenderer.h"

#include <chrono>
#include <vector>

#include "VideoLog.h"
#include "demux/BitstreamUtil.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

namespace {

int64_t NowSteadyNs() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

SurfaceCodecRenderer::SurfaceCodecRenderer() : now_(NowSteadyNs) {}

SurfaceCodecRenderer::~SurfaceCodecRenderer() = default;

Status SurfaceCodecRenderer::EnsurePort() {
  if (port_ != nullptr) return Status::Ok();
  if (!makePort_) {
    return Status::Fail(kErrPreviewRenderFailed, "no decoder factory");
  }
  Status st = Status::Ok();
  port_ = makePort_(track_, &st);
  if (port_ == nullptr) {
    return st.ok ? Status::Fail(kErrDecoderUnavailable, "decoder") : st;
  }
  queuedSinceStart_ = false;
  inputsQueued_ = 0;
  inputsSinceOutput_ = 0;
  loggedFirstOutput_ = false;
  return Status::Ok();
}

void SurfaceCodecRenderer::ClosePortLocked() {
  port_.reset();
  queuedSinceStart_ = false;
  heldOutput_ = -1;
}

Status SurfaceCodecRenderer::Configure(const VideoTrackInfo& track) {
  std::lock_guard<std::mutex> lock(mu_);
  ClosePortLocked();
  track_ = track;
  firstShown_ = false;
  watchdog_.Reset();
  return EnsurePort();
}

Status SurfaceCodecRenderer::Submit(const EncodedPacket& pkt, bool displayFlag,
                                    uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  auto st = EnsurePort();
  if (!st.ok) return st;
  std::vector<uint8_t> annexb;
  const uint8_t* data = pkt.payload.data();
  size_t size = pkt.payload.size();
  bool converted = false;
  st = BitstreamUtil::SampleToAnnexB(track_.codec, track_.codecConfig, data,
                                     size, &annexb, &converted);
  if (!st.ok) return st;
  if (converted) {
    data = annexb.data();
    size = annexb.size();
  }
  const ssize_t slot = port_->DequeueInput(0);
  if (slot < 0) {
    // The decoder has no free input slot. That, and only that, ends feeding:
    // the feeder keeps the packet and offers it again.
    watchdog_.OnInputRefused();
    return Status::Fail(kErrTryAgain, "input buffer");
  }
  if (port_->InputCapacity(slot) < size) {
    port_->ReturnInput(slot);
    return Status::Fail(kErrDecodeFailed, "input size");
  }
  const uint32_t flags = (pkt.flags & kSampleKey) ? kPortKeyFrame : 0;
  if (!port_->QueueInput(slot, data, size, pkt.ptsUs, flags)) {
    port_->ReturnInput(slot);
    return Status::Fail(kErrDecodeFailed, "input size");
  }
  displayByPts_[pkt.ptsUs] = displayFlag;
  queuedSinceStart_ = true;
  if (inputsSinceOutput_ == 0) firstInputNs_ = now_();
  ++inputsQueued_;
  ++inputsSinceOutput_;
  watchdog_.OnInput(now_());
  return Status::Ok();
}

bool SurfaceCodecRenderer::ReadyForMore() const {
  std::lock_guard<std::mutex> lock(mu_);
  return port_ != nullptr;
}

int64_t SurfaceCodecRenderer::inputsQueued() const {
  std::lock_guard<std::mutex> lock(mu_);
  return inputsQueued_;
}

void SurfaceCodecRenderer::SetPrerollUntil(int64_t tUs) {
  std::lock_guard<std::mutex> lock(mu_);
  prerollUntilUs_ = tUs;
}

void SurfaceCodecRenderer::Flush(uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  firstShown_ = false;
  displayByPts_.clear();
  prerollUntilUs_ = 0;
  const bool afterEos = eosQueued_;
  eosQueued_ = false;
  eosWanted_ = false;
  heldOutput_ = -1;
  inputsSinceOutput_ = 0;
  watchdog_.OnFlush();
  if (!port_) return;
  // After BUFFER_FLAG_END_OF_STREAM, flush is not enough on some devices —
  // recreate so the next loop/seek can decode from the start again.
  if (afterEos) {
    VIDEO_LOGW("video.preview.flush recreate_after_eos gen=%llu",
               static_cast<unsigned long long>(gen));
    ClosePortLocked();
    (void)EnsurePort();
    queuedSinceStart_ = false;
    return;
  }
  if (queuedSinceStart_) {
    port_->Flush();
    queuedSinceStart_ = false;
  }
}

bool SurfaceCodecRenderer::TryQueueEosLocked() {
  if (!port_ || eosQueued_) return eosQueued_;
  const ssize_t slot = port_->DequeueInput(0);
  if (slot < 0) return false;
  if (!port_->QueueInput(slot, nullptr, 0, 0, kPortEndOfStream)) {
    port_->ReturnInput(slot);
    return false;
  }
  eosQueued_ = true;
  return true;
}

void SurfaceCodecRenderer::SignalEos(uint64_t gen) {
  std::lock_guard<std::mutex> lock(mu_);
  gen_ = gen;
  if (!port_ || eosQueued_) return;
  // The decoder can be full of the packets fed ahead; Drain offers the EOS
  // again until a slot frees up (the feeder signals it only once).
  eosWanted_ = true;
  (void)TryQueueEosLocked();
  watchdog_.OnNoMoreInput();
}

void SurfaceCodecRenderer::Drain(int64_t clockUs, int64_t nowNs,
                                 int64_t vsyncNs) {
  std::function<void(uint64_t, int64_t)> firstCb;
  std::function<void(uint64_t, int64_t)> frameCb;
  std::function<void(uint64_t)> eosCb;
  uint64_t cbGen = 0;
  int64_t cbPts = 0;
  bool fireFirst = false;
  bool fireFrame = false;
  bool fireEos = false;
  bool fireFail = false;
  std::function<void(Status)> failCb;
  Status failStatus = Status::Ok();

  {
    std::lock_guard<std::mutex> lock(mu_);
    if (!port_) return;
    if (eosWanted_ && !eosQueued_) (void)TryQueueEosLocked();
    const int64_t vs = vsyncNs > 0 ? vsyncNs : vsyncNs_.load();
    auto releaseHeld = [&](bool render, int64_t atNs) {
      if (heldOutput_ < 0) return;
      if (render) {
        port_->ReleaseOutput(heldOutput_, true, atNs);
        ++stats_.rendered;
        if (!firstShown_) {
          firstShown_ = true;
          fireFirst = true;
          cbGen = gen_;
          cbPts = heldPtsUs_;
          firstCb = onFirstFrameShown;
        }
        fireFrame = true;
        frameCb = onFrameShown;
        stats_.avOffsetMsMean =
            stats_.avOffsetMsMean * 0.9 + (heldPtsUs_ - clockUs) / 10000.0;
      } else {
        port_->ReleaseOutput(heldOutput_, false, 0);
        ++stats_.dropped;
      }
      heldOutput_ = -1;
    };

    auto decide = [&](int64_t ptsUs) {
      // Clock is frozen (rate 0) while seeking. Waiting for pts≈clock would
      // hold the first frame forever and never leave PreviewState::Seeking.
      if (!firstShown_) {
        FrameScheduleResult r;
        r.decision = FrameDecision::Release;
        r.releaseAtNs = nowNs;
        return r;
      }
      return FrameScheduler::Decide(ptsUs, clockUs, nowNs, vs, 33333);
    };

    if (heldOutput_ >= 0) {
      auto d = decide(heldPtsUs_);
      if (d.decision == FrameDecision::Drop) {
        releaseHeld(false, 0);
      } else if (d.decision == FrameDecision::Release) {
        releaseHeld(heldDisplay_, d.releaseAtNs);
      } else {
        return;
      }
    }

    SurfaceCodecPort::Output info;
    SurfaceCodecPort::OutKind kind = SurfaceCodecPort::OutKind::TryAgain;
    for (int n = 0; n < 4; ++n) {
      kind = port_->DequeueOutput(n == 0 ? 5000 : 0, &info);
      if (kind == SurfaceCodecPort::OutKind::TryAgain) {
        if (watchdog_.Silent(nowNs)) {
          fireFail = true;
          failCb = onFailed;
          failStatus = Status::Fail(
              kErrCodecUnsupported,
              std::string("decoder ") + port_->name() +
                  " produced no frame for this stream");
          VIDEO_LOGW("video.preview %s emitted no frame after %lld inputs",
                     port_->name(),
                     static_cast<long long>(inputsSinceOutput_));
          break;
        }
        return;
      }
      if (kind == SurfaceCodecPort::OutKind::FormatChanged) continue;
      break;
    }
    if (fireFail) {
      // fall through to the callbacks below, outside the lock
    } else if (kind != SurfaceCodecPort::OutKind::Buffer) {
      return;
    } else if (info.flags & kPortEndOfStream) {
      port_->ReleaseOutput(info.index, false, 0);
      fireEos = true;
      cbGen = gen_;
      eosCb = onEos;
    } else {
      if (!loggedFirstOutput_) {
        loggedFirstOutput_ = true;
        VIDEO_LOGI(
            "video.preview first-output decoder=%s inputs=%lld after=%lldms",
            port_->name(), static_cast<long long>(inputsSinceOutput_),
            static_cast<long long>((now_() - firstInputNs_) / 1000000));
      }
      inputsSinceOutput_ = 0;
      watchdog_.OnOutput();
      heldOutput_ = info.index;
      heldPtsUs_ = info.ptsUs;
      heldDisplay_ = true;
      auto it = displayByPts_.find(info.ptsUs);
      if (it != displayByPts_.end()) {
        heldDisplay_ = it->second;
        displayByPts_.erase(it);
      } else if (prerollUntilUs_ > 0 && info.ptsUs < prerollUntilUs_) {
        heldDisplay_ = false;
      }
      auto d = decide(heldPtsUs_);
      if (d.decision == FrameDecision::Drop) {
        releaseHeld(false, 0);
      } else if (d.decision == FrameDecision::Release) {
        releaseHeld(heldDisplay_, d.releaseAtNs);
      }
    }
  }

  // Callbacks must run without mu_: loop seek Flushes the codec (same mutex).
  if (fireFail && failCb) failCb(failStatus);
  if (fireEos && eosCb) eosCb(cbGen);
  if (fireFirst && firstCb) firstCb(cbGen, cbPts);
  if (fireFrame && frameCb) frameCb(cbGen, cbPts);
}

VideoRenderStats SurfaceCodecRenderer::stats() const {
  std::lock_guard<std::mutex> lock(mu_);
  return stats_;
}

void SurfaceCodecRenderer::Close() {
  std::lock_guard<std::mutex> lock(mu_);
  ClosePortLocked();
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
