#include "compose/EncodePipeline.h"

#include <algorithm>
#include <chrono>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

double NowMs() {
  return std::chrono::duration<double, std::milli>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

}  // namespace

EncodePipeline::EncodePipeline(Renderer* renderer, OutputSink* sink, PipelineOptions options)
    : renderer_(renderer), sink_(sink), options_(options) {}

EncodePipeline::~EncodePipeline() {
  if (renderer_ != nullptr) {
    // Leases outlive no device work: whatever is still held waits for its fence.
    (void)held_.Drain(*renderer_->device(), options_.stallUs);
    renderer_->ReleaseTarget(&canvas_);
  }
}

Status EncodePipeline::Begin(int width, int height, TextureFormat canvasFormat) {
  if (renderer_ == nullptr || sink_ == nullptr) {
    return Status::Fail(kErrComposeInternal, "pipeline without a renderer or sink");
  }
  auto c = renderer_->CreateTarget(width, height, canvasFormat);
  if (!c.ok()) {
    return c.status;
  }
  canvas_ = c.value;
  return Status::Ok();
}

Status EncodePipeline::WaitForSlot(std::vector<EncodedPacket>* out) {
  const double start = NowMs();
  bool waited = false;
  while (sink_->inFlight() >= sink_->depth()) {
    waited = true;
    Status st = sink_->Pump(options_.stallUs, out);
    if (!st.ok) {
      return st;
    }
    held_.Collect(*renderer_->device());
    if (sink_->inFlight() >= sink_->depth() && NowMs() - start > options_.stallUs / 1000.0) {
      return Status::Fail(kErrEncodeFailed, "encoder output stalled (no free slot)");
    }
  }
  if (waited) {
    ++stats_.slotWaits;
    stats_.waitMs += NowMs() - start;
  }
  return Status::Ok();
}

Status EncodePipeline::Push(const Scene& scene, const FrameLookup& frames,
                            std::vector<std::shared_ptr<void>> leases, int64_t ptsUs,
                            std::vector<EncodedPacket>* out) {
  if (canvas_.target == 0) {
    return Status::Fail(kErrComposeInternal, "pipeline not begun");
  }
  Status st = WaitForSlot(out);
  if (!st.ok) {
    return st;
  }
  const double t0 = NowMs();
  st = renderer_->Render(scene, frames, canvas_);
  if (!st.ok) {
    return st;
  }
  const double t1 = NowMs();
  st = sink_->Record(*renderer_, canvas_, ptsUs);
  if (!st.ok) {
    return st;
  }
  const double t2 = NowMs();
  auto fence = renderer_->device()->Submit();
  if (!fence.ok()) {
    return fence.status;
  }
  const double t3 = NowMs();
  stats_.sceneMs += t1 - t0;
  stats_.recordMs += t2 - t1;
  stats_.submitMs += t3 - t2;
  for (auto& l : leases) {
    held_.Hold(fence.value, std::move(l));
  }
  stats_.renderMs += NowMs() - t0;
  stats_.maxInFlight = std::max(stats_.maxInFlight, sink_->inFlight());
  ++stats_.frames;
  st = sink_->Submitted(fence.value, out);
  if (!st.ok) {
    return st;
  }
  if (options_.serial) {
    const double w0 = NowMs();
    while (sink_->inFlight() > 0) {
      st = sink_->Pump(options_.stallUs, out);
      if (!st.ok) {
        return st;
      }
      if (NowMs() - w0 > options_.stallUs / 1000.0) {
        return Status::Fail(kErrEncodeFailed, "encoder output stalled");
      }
    }
    st = held_.Drain(*renderer_->device(), options_.stallUs);
    stats_.waitMs += NowMs() - w0;
    return st;
  }
  return Poll(out);
}

Status EncodePipeline::Poll(std::vector<EncodedPacket>* out) {
  held_.Collect(*renderer_->device());
  return sink_->Pump(0, out);
}

Status EncodePipeline::WaitIdle(std::vector<EncodedPacket>* out) {
  Status st = held_.Drain(*renderer_->device(), options_.stallUs);
  if (!st.ok) return st;
  return sink_->Pump(0, out);
}

Status EncodePipeline::Finish(std::vector<EncodedPacket>* out) {
  Status st = sink_->Finish(out);
  Status drained = held_.Drain(*renderer_->device(), options_.stallUs);
  if (!st.ok) {
    return st;
  }
  return drained;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
