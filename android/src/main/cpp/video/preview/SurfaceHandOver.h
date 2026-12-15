#pragma once

#include "../../common/SoReleaseNoThrow.h"
#include <cstdint>
#include <memory>
#include <utility>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace preview {

/**
 * Why this exists: a window that a CPU producer posted to (lock/unlockAndPost)
 * stays connected as that producer, and MediaCodec can no longer configure on
 * it. A GL producer disconnects when its EGL surface is destroyed. So FFmpeg
 * frames are drawn through GL and the presenter must release the window before
 * the next decoder session opens.
 */

/** One GL connection to a window: opens lazily, draws RGBA, closes. */
class IWindowGl {
 public:
  virtual ~IWindowGl() = default;
  /** Connect to the platform window (create the GL surface). */
  virtual Status Open(void* window) = 0;
  /** Draw a tightly packed RGBA image stretched over the whole window. */
  virtual Status Draw(const uint8_t* rgba, int w, int h, bool mirror) = 0;
  /** Disconnect from the window (destroy the GL surface). Idempotent. */
  virtual void Close() = 0;
  virtual bool isOpen() const = 0;
};

/**
 * Keeps the GL connection to a window only while frames are shown and gives
 * it back on Release, so another producer can connect afterwards.
 */
class WindowPresenter {
 public:
  explicit WindowPresenter(std::unique_ptr<IWindowGl> gl)
      : gl_(std::move(gl)) {}
  ~WindowPresenter() { sherpaonnx::SoReleaseNoThrow([this] { Release(); }); }

  Status Present(void* window, const uint8_t* rgba, int w, int h, bool mirror) {
    if (window == nullptr || gl_ == nullptr) {
      return Status::Fail(kErrPreviewRenderFailed, "no surface");
    }
    if (!gl_->isOpen()) {
      Status st = gl_->Open(window);
      if (!st.ok) return st;
    }
    return gl_->Draw(rgba, w, h, mirror);
  }

  /** Disconnect from the window. Safe to call any number of times. */
  void Release() {
    if (gl_) gl_->Close();
  }

  bool connected() const { return gl_ != nullptr && gl_->isOpen(); }

 private:
  std::unique_ptr<IWindowGl> gl_;
};

/** Anything that holds the window while it is open. */
class IClosable {
 public:
  virtual ~IClosable() = default;
  virtual void Close() = 0;
};

/**
 * Window ownership: every attach hands over one new reference (the platform
 * call that makes the window from a Surface counts one each time). The holder
 * keeps exactly one: a window it already holds gives the extra reference back,
 * another window replaces the old one, which is released.
 */
template <class W, class ReleaseFn>
W* AdoptWindow(W* held, W* incoming, ReleaseFn release) {
  if (held != nullptr && held == incoming) {
    release(incoming);
    return held;
  }
  if (held != nullptr) release(held);
  return incoming;
}

/** Close the renderer that holds a window and drop it. */
template <class R>
void CloseHeld(std::unique_ptr<R>& slot) {
  if (slot) {
    slot->Close();
    slot.reset();
  }
}

/**
 * Replace the renderer that holds a window with the next one: the old one is
 * closed (its producer disconnects) before the factory opens the new one. A
 * factory that fails leaves the slot empty.
 */
template <class R, class Factory>
auto HandOver(std::unique_ptr<R>& slot, Factory&& make) {
  CloseHeld(slot);
  return make();
}

}  // namespace preview
}  // namespace video
}  // namespace sherpa_onnx
