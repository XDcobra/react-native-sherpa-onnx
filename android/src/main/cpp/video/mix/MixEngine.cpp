#include "mix/MixEngine.h"

#include <algorithm>
#include <cstring>

namespace sherpa_onnx {
namespace video {
namespace mix {

MixEngine::MixEngine(int sampleRate, int channels)
    : rate_(sampleRate),
      channels_(channels),
      swapFrames_(std::max(1, sampleRate / 100)) {
  for (auto& r : retired_) r.store(nullptr);
  scratch_.resize(static_cast<size_t>(kMaxBlock) * static_cast<size_t>(channels_));
  overflow_.reserve(kRetired);
}

MixEngine::~MixEngine() {
  delete pending_.exchange(nullptr);
  for (auto& r : retired_) delete r.exchange(nullptr);
  for (Slot* s : overflow_) delete s;
  delete fadeFrom_;
  delete current_;
}

void MixEngine::Publish(CompiledPtr plan) {
  Collect();
  auto* s = new Slot{std::move(plan)};
  // A plan that was never taken is simply replaced.
  delete pending_.exchange(s, std::memory_order_acq_rel);
}

void MixEngine::RequestSeek(int64_t frame) {
  seek_.store(std::max<int64_t>(0, frame), std::memory_order_release);
}

void MixEngine::Collect() {
  for (auto& r : retired_) delete r.exchange(nullptr, std::memory_order_acq_rel);
}

void MixEngine::Retire(Slot* s) {
  if (s == nullptr) return;
  for (auto& r : retired_) {
    Slot* expected = nullptr;
    if (r.compare_exchange_strong(expected, s, std::memory_order_acq_rel)) return;
  }
  // The control thread has not collected for a while; keep it for later.
  if (overflow_.size() < overflow_.capacity()) {
    overflow_.push_back(s);
    return;
  }
  // Never free here: keep the newest by retrying the overflow first.
  overflow_.back() = s;  // Unreachable in practice (16 + 16 swaps without Collect).
}

int64_t MixEngine::Render(float* out, int count) {
  count = std::clamp(count, 0, kMaxBlock);
  // Hand back what the control thread can free now.
  while (!overflow_.empty()) {
    Slot* s = overflow_.back();
    bool placed = false;
    for (auto& r : retired_) {
      Slot* expected = nullptr;
      if (r.compare_exchange_strong(expected, s, std::memory_order_acq_rel)) {
        placed = true;
        break;
      }
    }
    if (!placed) break;
    overflow_.pop_back();
  }
  const int64_t seek = seek_.exchange(-1, std::memory_order_acq_rel);
  if (seek >= 0) {
    cursor_.store(seek, std::memory_order_release);
    if (fadeFrom_ != nullptr) {
      Retire(fadeFrom_);
      fadeFrom_ = nullptr;
    }
  }
  // A new plan is taken at a block boundary, never in the middle of a swap fade.
  if (fadeFrom_ == nullptr) {
    if (Slot* next = pending_.exchange(nullptr, std::memory_order_acq_rel)) {
      if (current_ != nullptr && seek < 0) {
        fadeFrom_ = current_;
        fadeDone_ = 0;
      } else {
        Retire(current_);
      }
      current_ = next;
      frames_.store(current_->plan ? current_->plan->frames : 0, std::memory_order_release);
      swaps_.fetch_add(1, std::memory_order_relaxed);
    }
  }
  const int64_t at = cursor_.load(std::memory_order_acquire);
  const size_t samples = static_cast<size_t>(count) * static_cast<size_t>(channels_);
  if (current_ == nullptr || !current_->plan) {
    std::memset(out, 0, samples * sizeof(float));
  } else {
    RenderMix(*current_->plan, at, count, out);
  }
  if (fadeFrom_ != nullptr) {
    if (fadeFrom_->plan) {
      RenderMix(*fadeFrom_->plan, at, count, scratch_.data());
    } else {
      std::memset(scratch_.data(), 0, samples * sizeof(float));
    }
    const int C = channels_;
    int i = 0;
    for (; i < count && fadeDone_ < swapFrames_; ++i, ++fadeDone_) {
      const float w = static_cast<float>(fadeDone_) / static_cast<float>(swapFrames_);
      for (int c = 0; c < C; ++c) {
        const size_t j = static_cast<size_t>(i) * C + c;
        out[j] = scratch_[j] + (out[j] - scratch_[j]) * w;
      }
    }
    if (fadeDone_ >= swapFrames_) {
      Retire(fadeFrom_);
      fadeFrom_ = nullptr;
    }
  }
  cursor_.store(at + count, std::memory_order_release);
  return at;
}

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
