#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <mutex>

namespace sherpa_onnx {
namespace video {

/**
 * Whether the GPU may run export work now (G5). iOS allows no GPU work in the
 * background: the module closes the gate when the app resigns active (unless a
 * continued-processing task with GPU resources holds it open) and opens it
 * again when the app becomes active. A GPU export checks it between frames:
 * closed, it lets the frames in flight finish, reports `paused`, waits, and
 * reports `resumed`. Elsewhere the gate stays open.
 */
class ExportGate {
 public:
  static ExportGate& Instance();

  void SetOpen(bool open);
  bool open() const;
  /** Times the gate closed since the process started (a pause happened in between). */
  uint64_t closures() const;
  /**
   * Blocks while the gate is closed; false when `cancel` was raised first.
   * Checks `cancel` every 50 ms.
   */
  bool WaitOpen(std::atomic<bool>* cancel);

 private:
  ExportGate() = default;
  mutable std::mutex mu_;
  std::condition_variable cv_;
  bool open_ = true;
  uint64_t closures_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx
