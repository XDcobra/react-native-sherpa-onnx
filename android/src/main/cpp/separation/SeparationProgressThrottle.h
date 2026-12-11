#ifndef SHERPA_ONNX_SEPARATION_PROGRESS_THROTTLE_H
#define SHERPA_ONNX_SEPARATION_PROGRESS_THROTTLE_H

#include <cstdint>
#include <exception>
#include <functional>

namespace sherpaonnx {

/** See SeparationProgressFn in sherpa-onnx-separation-wrapper.h. */
using SeparationProgressSink = std::function<void(int32_t done, int32_t total)>;

/**
 * Thins upstream's per-chunk separation progress: forwards a step when it reaches a new whole
 * percent and always the last one (once). Never throws: the callback runs inside the upstream
 * C API, which has no handler for a C++ exception.
 */
class SeparationProgressThrottle {
 public:
  explicit SeparationProgressThrottle(const SeparationProgressSink& sink) : sink_(sink) {}

  void Report(int32_t done, int32_t total) noexcept {
    if (!sink_ || total <= 0 || finished_) return;
    if (done < 0) done = 0;
    if (done > total) done = total;
    const int32_t percent =
        static_cast<int32_t>((static_cast<int64_t>(done) * 100) / total);
    const bool last = done >= total;
    if (!last && percent <= lastPercent_) return;
    lastPercent_ = percent;
    finished_ = last;
    try {
      sink_(done, total);
    } catch (const std::exception&) {
    } catch (...) {
    }
  }

 private:
  SeparationProgressSink sink_;
  int32_t lastPercent_ = -1;
  bool finished_ = false;
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SEPARATION_PROGRESS_THROTTLE_H
