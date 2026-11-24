#include "encode/ExportGate.h"

#include <chrono>

namespace sherpa_onnx {
namespace video {

ExportGate& ExportGate::Instance() {
  static ExportGate gate;
  return gate;
}

void ExportGate::SetOpen(bool open) {
  {
    std::lock_guard<std::mutex> lock(mu_);
    if (open_ && !open) ++closures_;
    open_ = open;
  }
  cv_.notify_all();
}

bool ExportGate::open() const {
  std::lock_guard<std::mutex> lock(mu_);
  return open_;
}

uint64_t ExportGate::closures() const {
  std::lock_guard<std::mutex> lock(mu_);
  return closures_;
}

bool ExportGate::WaitOpen(std::atomic<bool>* cancel) {
  std::unique_lock<std::mutex> lock(mu_);
  while (!open_) {
    if (cancel != nullptr && cancel->load()) return false;
    cv_.wait_for(lock, std::chrono::milliseconds(50));
  }
  return !(cancel != nullptr && cancel->load());
}

}  // namespace video
}  // namespace sherpa_onnx
