#include "encode/AudioBufferPcmSource.h"

#include <algorithm>
#include <cstring>

namespace sherpa_onnx {
namespace video {

Result<std::unique_ptr<AudioBufferPcmSource>> AudioBufferPcmSource::Open(
    const std::string& bufferId) {
  Result<std::unique_ptr<AudioBufferPcmSource>> r;
  std::unique_ptr<AudioBufferPcmSource> src(new AudioBufferPcmSource());
  std::string code;
  std::string message;
  if (!pa_acquire_offline_sample_view(bufferId, -1, -1, &src->view_, &code,
                                      &message)) {
    r.status = Status::Fail(
        kErrInvalidArgument,
        "audio buffer " + bufferId + ": " + (message.empty() ? code : message));
    return r;
  }
  if (!src->view_.entry || src->view_.entry->channelCount != 1) {
    r.status = Status::Fail(kErrInvalidArgument,
                            "audio buffer " + bufferId + " must be mono");
    return r;
  }
  if (src->view_.sampleRate <= 0 || src->view_.count == 0 ||
      src->view_.data == nullptr) {
    r.status = Status::Fail(kErrInvalidArgument,
                            "audio buffer " + bufferId + " is empty");
    return r;
  }
  r.value = std::move(src);
  return r;
}

int64_t AudioBufferPcmSource::Read(int64_t offset, float* dst, int64_t count) {
  const int64_t total = frameCount();
  if (offset < 0 || offset >= total || count <= 0) {
    return 0;
  }
  const int64_t n = std::min(count, total - offset);
  std::memcpy(dst, view_.data + offset, static_cast<size_t>(n) * sizeof(float));
  return n;
}

}  // namespace video
}  // namespace sherpa_onnx
