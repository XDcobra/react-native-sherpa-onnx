#import "PixelBufferSink.h"

#import <CoreVideo/CoreVideo.h>
#import <dispatch/dispatch.h>

#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Frames go to VideoToolbox from the GPU's completion: the command buffer's
 * completion handler (`GpuDevice::OnComplete`) queues a hand-over on a serial
 * queue of the sink, which passes every finished frame, oldest first, to
 * `EncodePixelBuffer`. The export thread never waits for the GPU to hand a
 * frame over; it only releases the textures of frames already handed over and
 * collects the packets (`Pump`). A backend without completion callbacks falls
 * back to handing over from `Pump` after the fence.
 */
struct PixelBufferSink::Impl {
  GpuDevice* device;
  EncoderBackend* encoder;
  OutputColor output;
  int width;
  int height;
  int slots;
  struct Frame {
    CVPixelBufferRef buffer = nullptr;
    TargetTexture y;
    TargetTexture uv;
    FenceValue fence = 0;
    int64_t ptsUs = 0;
    /** Taken by the hand-over (VideoToolbox is being given it). */
    bool claimed = false;
    /** Given to VideoToolbox (or dropped: the GPU refused it). */
    bool handed = false;
  };
  std::mutex mu;
  std::condition_variable cv;
  std::deque<Frame> frames;
  std::vector<EncodedPacket> packets;
  Status error = Status::Ok();
  bool callbacks = false;
  dispatch_queue_t queue = nullptr;
  /** Hand-overs queued and not run yet (the sink waits for them before it goes). */
  int pendingHandovers = 0;

  /** Textures go through the device: the export thread only. */
  void ReleaseTextures(Frame* f) {
    for (TargetTexture* t : {&f->y, &f->uv}) {
      if (t->target != 0) device->ReleaseRenderTarget(t->target);
      if (t->texture != 0) device->ReleaseTexture(t->texture);
      *t = {};
    }
  }

  static void ReleaseBuffer(Frame* f) {
    if (f->buffer != nullptr) {
      CVPixelBufferRelease(f->buffer);
      f->buffer = nullptr;
    }
  }

  /** Every finished frame, oldest first, to VideoToolbox (the hand-over queue). */
  void HandOver() {
    std::unique_lock<std::mutex> lock(mu);
    for (size_t i = 0; i < frames.size(); ++i) {
      Frame& f = frames[i];
      if (f.fence == 0 || !device->IsComplete(f.fence)) break;
      if (f.claimed) continue;
      f.claimed = true;
      if (device->SubmissionFailed(f.fence)) {
        f.handed = true;
        // The GPU refused the frame (iOS background): nothing was rendered.
        ReleaseBuffer(&f);
        if (error.ok) {
          error = Status::Fail(kErrGpuPaused, "the GPU refused the frame (app in the background)");
        }
        continue;
      }
      if (!error.ok) {
        ReleaseBuffer(&f);
        f.handed = true;
        continue;
      }
      CVPixelBufferRef pb = f.buffer;
      f.buffer = nullptr;
      const int64_t pts = f.ptsUs;
      lock.unlock();
      // No packets here: the export thread is their only consumer
      // (DrainAvailable in Pump), so they stay in the encoder's order.
      Status st = encoder->EncodePixelBuffer(pb, pts, nullptr);
      CVPixelBufferRelease(pb);
      lock.lock();
      // `f` is still valid (the deque only grows at the back and loses handed
      // frames at the front), but indices may have shifted: scan again.
      f.handed = true;
      if (!st.ok && error.ok) error = st;
      i = static_cast<size_t>(-1);
    }
    --pendingHandovers;
    cv.notify_all();
  }
};

PixelBufferSink::PixelBufferSink(GpuDevice* device, EncoderBackend* encoder,
                                 const OutputColor& output, int width, int height, int slots)
    : impl_(new Impl{device, encoder, output, width, height, std::max(1, slots)}) {
  impl_->queue = dispatch_queue_create("sherpa.video.pool-handover", DISPATCH_QUEUE_SERIAL);
}

PixelBufferSink::~PixelBufferSink() {
  Impl& m = *impl_;
  for (auto& f : m.frames) {
    if (f.fence != 0) (void)m.device->Wait(f.fence, 5'000'000);
  }
  {
    // The hand-overs that were queued run before the frames go.
    std::unique_lock<std::mutex> lock(m.mu);
    m.cv.wait_for(lock, std::chrono::seconds(5), [&] { return m.pendingHandovers <= 0; });
  }
  dispatch_sync(m.queue, ^{
                });
  for (auto& f : m.frames) {
    m.ReleaseTextures(&f);
    Impl::ReleaseBuffer(&f);
  }
}

int PixelBufferSink::depth() const { return impl_->slots; }

int PixelBufferSink::inFlight() const {
  std::lock_guard<std::mutex> lock(impl_->mu);
  return static_cast<int>(impl_->frames.size());
}

Status PixelBufferSink::Record(Renderer& renderer, const TargetTexture& canvas, int64_t ptsUs) {
  Impl& m = *impl_;
  if (inFlight() >= m.slots) {
    return Status::Fail(kErrInvalidState, "pixel buffer sink full");
  }
  Impl::Frame f;
  f.ptsUs = ptsUs;
  // Made by the encoder under its lock: the hand-over queue may recreate the
  // session (and free its pool) at the same time (iOS after the background).
  f.buffer = static_cast<CVPixelBufferRef>(m.encoder->CreatePoolPixelBuffer());
  if (f.buffer == nullptr) {
    if (m.encoder->pixelBufferPool() == nullptr) {
      return Status::Fail(kErrInvalidState, "the encoder has no pixel buffer pool");
    }
    return Status::Fail(kErrEncodeFailed, "CVPixelBufferPoolCreatePixelBuffer");
  }
  const bool ten = m.output.bitDepth > 8;
  Status st = Status::Ok();
  for (int plane = 0; plane < 2 && st.ok; ++plane) {
    ExternalImageDesc d;
    d.platformImage = f.buffer;
    d.plane = plane;
    d.format = plane == 0 ? (ten ? TextureFormat::R16 : TextureFormat::R8)
                          : (ten ? TextureFormat::Rg16 : TextureFormat::Rg8);
    auto tex = m.device->ImportExternal(d);
    if (!tex.ok()) {
      st = tex.status;
      break;
    }
    auto rt = m.device->CreateRenderTarget(tex.value);
    TargetTexture& t = plane == 0 ? f.y : f.uv;
    t.texture = tex.value;
    if (!rt.ok()) {
      st = rt.status;
      break;
    }
    t.target = rt.value;
    t.format = d.format;
    t.width = plane == 0 ? m.width : (m.width + 1) / 2;
    t.height = plane == 0 ? m.height : (m.height + 1) / 2;
  }
  if (st.ok) st = renderer.ToOutputPlanes(canvas, m.output, f.y, f.uv);
  if (!st.ok) {
    m.ReleaseTextures(&f);
    Impl::ReleaseBuffer(&f);
    return st;
  }
  std::lock_guard<std::mutex> lock(m.mu);
  m.frames.push_back(f);
  return Status::Ok();
}

Status PixelBufferSink::Submitted(FenceValue fence, std::vector<EncodedPacket>* out) {
  (void)out;
  Impl* m = impl_.get();
  {
    std::lock_guard<std::mutex> lock(m->mu);
    if (m->frames.empty() || m->frames.back().fence != 0) {
      return Status::Fail(kErrInvalidState, "submitted without a recorded frame");
    }
    m->frames.back().fence = fence;
    if (skipFence_) return Status::Ok();  // tests: handed over from Pump, fence ignored
    ++m->pendingHandovers;
  }
  dispatch_queue_t q = m->queue;
  m->callbacks = m->device->OnComplete(fence, [m, q]() {
    dispatch_async(q, ^{
      m->HandOver();
    });
  });
  if (!m->callbacks) {
    std::lock_guard<std::mutex> lock(m->mu);
    --m->pendingHandovers;
  }
  return Status::Ok();
}

Status PixelBufferSink::Pump(int64_t waitUs, std::vector<EncodedPacket>* out) {
  Impl& m = *impl_;
  if (!m.callbacks || skipFence_) {
    // No completion callbacks (or a red-run test): hand over here, after the fence.
    bool waited = false;
    for (;;) {
      FenceValue fence = 0;
      {
        std::lock_guard<std::mutex> lock(m.mu);
        if (m.frames.empty()) break;
        fence = m.frames.front().fence;
      }
      if (fence == 0) break;
      if (!skipFence_ && !m.device->IsComplete(fence)) {
        if (waitUs <= 0 || waited) break;
        Status st = m.device->Wait(fence, waitUs);
        waited = true;
        if (!st.ok) return st;
      }
      Impl::Frame f;
      {
        std::lock_guard<std::mutex> lock(m.mu);
        f = m.frames.front();
        m.frames.pop_front();
      }
      m.ReleaseTextures(&f);
      if (!skipFence_ && m.device->SubmissionFailed(f.fence)) {
        Impl::ReleaseBuffer(&f);
        return Status::Fail(kErrGpuPaused, "the GPU refused the frame (app in the background)");
      }
      Status st = m.encoder->EncodePixelBuffer(f.buffer, f.ptsUs, out);
      Impl::ReleaseBuffer(&f);
      if (!st.ok) return st;
    }
    return m.encoder->DrainAvailable(out);
  }
  std::unique_lock<std::mutex> lock(m.mu);
  if (waitUs > 0 && !m.frames.empty() && !m.frames.front().handed && m.error.ok) {
    m.cv.wait_for(lock, std::chrono::microseconds(waitUs),
                  [&] { return m.frames.empty() || m.frames.front().handed || !m.error.ok; });
  }
  std::vector<Impl::Frame> done;
  while (!m.frames.empty() && m.frames.front().handed) {
    done.push_back(m.frames.front());
    m.frames.pop_front();
  }
  out->insert(out->end(), std::make_move_iterator(m.packets.begin()),
              std::make_move_iterator(m.packets.end()));
  m.packets.clear();
  const Status error = m.error;
  lock.unlock();
  for (auto& f : done) {
    m.ReleaseTextures(&f);
    Impl::ReleaseBuffer(&f);
  }
  if (!error.ok) return error;
  return m.encoder->DrainAvailable(out);
}

Status PixelBufferSink::Finish(std::vector<EncodedPacket>* out) {
  const auto start = std::chrono::steady_clock::now();
  while (inFlight() > 0) {
    Status st = Pump(100'000, out);
    if (!st.ok) return st;
    if (std::chrono::steady_clock::now() - start > std::chrono::seconds(10)) {
      return Status::Fail(kErrInvalidState, "pixel buffer sink: frames never finished");
    }
  }
  return impl_->encoder->Flush(out);
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
