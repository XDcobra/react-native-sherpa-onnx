#include "compose/DecodeAhead.h"

#include <algorithm>
#include <chrono>
#include <string>
#include <utility>

namespace sherpa_onnx {
namespace video {
namespace compose {

DecodeAhead::DecodeAhead(PacketSource* source, const Timeline* timeline,
                         std::shared_ptr<DecoderBackend> decoder, std::vector<int64_t> sequence,
                         size_t start)
    : DecodeAhead(source, timeline, std::move(decoder), std::move(sequence), start, Options()) {}

DecodeAhead::DecodeAhead(PacketSource* source, const Timeline* timeline,
                         std::shared_ptr<DecoderBackend> decoder, std::vector<int64_t> sequence,
                         size_t start, Options options)
    : source_(source),
      timeline_(timeline),
      decoder_(std::move(decoder)),
      sequence_(std::move(sequence)),
      start_(start),
      options_(options) {
  if (options_.depth < 1) options_.depth = 1;
}

DecodeAhead::~DecodeAhead() { Stop(); }

void DecodeAhead::Start() {
  if (thread_.joinable()) return;
  thread_ = std::thread([this] { Run(); });
}

void DecodeAhead::Run() {
  // The decoded frame goes through untouched: binding is the export thread's.
  FrameBinder passThrough = [](DecodedRawFrame&& f) {
    Result<FrameBinding> b;
    b.value.lease = std::make_shared<DecodedRawFrame>(std::move(f));
    return b;
  };
  GpuDecodeSession::Options so;
  so.maxWaits = options_.maxWaits;
  so.cancelled = [this] {
    return stopping_.load() || (options_.cancel != nullptr && options_.cancel->load());
  };
  GpuDecodeSession session(source_, timeline_, decoder_, passThrough, so);
  session.MarkConfigured();
  for (size_t i = start_; i < sequence_.size(); ++i) {
    {
      std::unique_lock<std::mutex> lock(mu_);
      cv_.wait(lock, [&] { return stop_ || ready_.size() < options_.depth; });
      if (stop_) break;
      if (session.NeedsSeek(sequence_[i]) && bound_ < produced_) {
        // A flush would take back the buffers of frames not bound yet.
        ++seekWaits_;
        cv_.wait(lock, [&] { return stop_ || bound_ >= produced_; });
        if (stop_) break;
      }
    }
    auto b = session.Acquire(sequence_[i]);
    std::lock_guard<std::mutex> lock(mu_);
    seeks_ = session.seeks();
    decoded_ = session.decoded();
    if (!b.ok()) {
      error_ = b.status;
      failedAt_ = static_cast<int64_t>(i);
      break;
    }
    Ready r;
    r.pres = sequence_[i];
    r.frame = std::move(*std::static_pointer_cast<DecodedRawFrame>(b.value.lease));
    ready_.push_back(std::move(r));
    ++produced_;
    if (ready_.size() > maxReady_) maxReady_ = ready_.size();
    cv_.notify_all();
  }
  std::lock_guard<std::mutex> lock(mu_);
  finished_ = true;
  cv_.notify_all();
}

Status DecodeAhead::Take(int64_t* pres, DecodedRawFrame* out, int64_t timeoutUs) {
  std::unique_lock<std::mutex> lock(mu_);
  auto has = [&] { return stop_ || !ready_.empty() || finished_; };
  if (!has()) {
    ++starved_;
    // Slices, so that a cancel is seen within a few milliseconds.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::microseconds(timeoutUs);
    for (;;) {
      if (options_.cancel != nullptr && options_.cancel->load()) {
        return Status::Fail(kErrCancelled, "decode-ahead cancelled");
      }
      const auto now = std::chrono::steady_clock::now();
      if (now >= deadline) {
        return Status::Fail(kErrDecodeFailed,
                            "decode-ahead: no frame at position " +
                                std::to_string(start_ + taken_) + " in time");
      }
      const auto slice = std::min<std::chrono::steady_clock::duration>(
          deadline - now, std::chrono::milliseconds(5));
      if (cv_.wait_for(lock, slice, has)) break;
    }
  }
  if (!ready_.empty()) {
    *pres = ready_.front().pres;
    *out = std::move(ready_.front().frame);
    ready_.pop_front();
    ++taken_;
    cv_.notify_all();
    return Status::Ok();
  }
  if (stop_) {
    return Status::Fail(kErrCancelled, "decode-ahead stopped");
  }
  if (!error_.ok) {
    return error_;
  }
  return Status::Fail(kErrFrameOutOfRange, "decode-ahead: past the end of its sequence");
}

void DecodeAhead::Bound() {
  std::lock_guard<std::mutex> lock(mu_);
  ++bound_;
  cv_.notify_all();
}

int64_t DecodeAhead::seekWaits() const {
  std::lock_guard<std::mutex> lock(mu_);
  return seekWaits_;
}

void DecodeAhead::Stop() {
  stopping_ = true;
  {
    std::lock_guard<std::mutex> lock(mu_);
    stop_ = true;
    cv_.notify_all();
  }
  if (thread_.joinable()) thread_.join();
  std::lock_guard<std::mutex> lock(mu_);
  ready_.clear();
}

size_t DecodeAhead::position() const {
  std::lock_guard<std::mutex> lock(mu_);
  return start_ + taken_;
}

int64_t DecodeAhead::failedAt() const {
  std::lock_guard<std::mutex> lock(mu_);
  return failedAt_;
}

size_t DecodeAhead::maxReady() const {
  std::lock_guard<std::mutex> lock(mu_);
  return maxReady_;
}

int64_t DecodeAhead::starved() const {
  std::lock_guard<std::mutex> lock(mu_);
  return starved_;
}

int64_t DecodeAhead::decoded() const {
  std::lock_guard<std::mutex> lock(mu_);
  return decoded_;
}

int DecodeAhead::seeks() const {
  std::lock_guard<std::mutex> lock(mu_);
  return seeks_;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
