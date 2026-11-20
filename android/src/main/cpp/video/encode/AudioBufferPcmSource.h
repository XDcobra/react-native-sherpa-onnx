#pragma once

#include <memory>
#include <string>

#include "AudioRegistry.h"
#include "encode/ExportAudio.h"

namespace sherpa_onnx {
namespace video {

/**
 * Reads a pipeline offline AudioBuffer (`off_…`) in place (RAM or mmap, no
 * copy). The view keeps the buffer's storage alive for the whole export, even
 * if the id is released meanwhile.
 */
class AudioBufferPcmSource : public ExportPcmSource {
 public:
  /** `VIDEO_INVALID_ARGUMENT` for an unknown, empty or multi-channel buffer. */
  static Result<std::unique_ptr<AudioBufferPcmSource>> Open(
      const std::string& bufferId);

  int sampleRate() const override { return view_.sampleRate; }
  int64_t frameCount() const override {
    return static_cast<int64_t>(view_.count);
  }
  int64_t Read(int64_t offset, float* dst, int64_t count) override;

 private:
  PaOfflineSampleView view_;
};

}  // namespace video
}  // namespace sherpa_onnx
