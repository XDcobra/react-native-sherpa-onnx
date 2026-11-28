#include "compose/StillReadback.h"

#include <chrono>
#include <thread>

namespace sherpa_onnx {
namespace video {
namespace compose {

StillReadback::StillReadback(Renderer* renderer) : renderer_(renderer) {}

StillReadback::~StillReadback() {
  (void)held_.Drain(*renderer_->device(), 5'000'000);
  for (auto& t : tickets_) {
    renderer_->ReleaseTarget(&t.second.target);
  }
}

Result<uint32_t> StillReadback::Request(const Scene& scene, const FrameLookup& frames,
                                        std::vector<std::shared_ptr<void>> leases,
                                        TextureFormat format) {
  Result<uint32_t> r;
  auto target = renderer_->CreateTarget(scene.canvas.width, scene.canvas.height, format);
  if (!target.ok()) {
    r.status = target.status;
    return r;
  }
  Ticket t;
  t.target = target.value;
  Status st = renderer_->Render(scene, frames, t.target);
  if (st.ok) {
    auto rb = renderer_->device()->RequestReadback(
        t.target.target, RectI{0, 0, t.target.width, t.target.height});
    if (!rb.ok()) {
      st = rb.status;
    } else {
      t.readback = rb.value;
    }
  }
  if (st.ok) {
    auto fence = renderer_->device()->Submit();
    if (!fence.ok()) {
      st = fence.status;
    } else {
      t.fence = fence.value;
      for (auto& l : leases) {
        held_.Hold(fence.value, std::move(l));
      }
    }
  }
  if (!st.ok) {
    renderer_->ReleaseTarget(&t.target);
    r.status = st;
    return r;
  }
  r.value = ++next_;
  tickets_[r.value] = t;
  held_.Collect(*renderer_->device());
  return r;
}

bool StillReadback::Ready(uint32_t ticket) {
  auto it = tickets_.find(ticket);
  return it != tickets_.end() && renderer_->device()->IsComplete(it->second.fence);
}

Status StillReadback::Read(uint32_t ticket, void* dst, size_t stride) {
  auto it = tickets_.find(ticket);
  if (it == tickets_.end()) {
    return Status::Fail(kErrInvalidArgument, "unknown still");
  }
  if (!renderer_->device()->IsComplete(it->second.fence)) {
    return Status::Fail(kErrTryAgain, "still in flight");
  }
  // The GPU refused the submission (iOS in the background): its target and
  // staging buffer hold nothing, so there is no picture to return.
  const bool refused = renderer_->device()->SubmissionFailed(it->second.fence);
  Status st = renderer_->device()->ReadPixels(it->second.readback, dst, stride);
  if (refused) {
    st = Status::Fail(kErrGpuUnavailable,
                      "the GPU refused the still (app in the background); render it again "
                      "once the app is active");
  }
  if (!st.ok) {
    renderer_->ReleaseTarget(&it->second.target);
    tickets_.erase(it);
    held_.Collect(*renderer_->device());
    return st;
  }
  renderer_->ReleaseTarget(&it->second.target);
  tickets_.erase(it);
  held_.Collect(*renderer_->device());
  return Status::Ok();
}

Status StillReadback::ReadWait(uint32_t ticket, void* dst, size_t stride, double timeoutMs,
                               int pollUs) {
  const auto t0 = std::chrono::steady_clock::now();
  for (;;) {
    Status st = Read(ticket, dst, stride);
    if (st.ok || st.errorCode != kErrTryAgain) return st;
    const double ms = std::chrono::duration<double, std::milli>(
                          std::chrono::steady_clock::now() - t0)
                          .count();
    if (ms >= timeoutMs) {
      return Status::Fail(kErrGpuUnavailable,
                          "the GPU did not finish the still within " +
                              std::to_string(static_cast<int>(timeoutMs)) + " ms");
    }
    std::this_thread::sleep_for(std::chrono::microseconds(pollUs));
  }
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
