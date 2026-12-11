#include "peaks/PeaksFile.h"

#include <algorithm>
#include <atomic>
#include <stdexcept>
#include <string>

#include "common/SoError.h"
#include "jni/audio/AudioDecodeSession.h"
#include "peaks/PeaksCompute.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

namespace {

Status StreamFile(
    const std::string& path, std::atomic<bool>* cancel,
    const std::function<Status(int, int, int64_t)>& onInfo,
    const std::function<bool(const float*, int)>& onChunk) {
  int64_t durationUs = -1;
  try {
    const auto probe = sherpa::probeFileDuration(path.c_str());
    if (probe.durationUs >= 0) durationUs = probe.durationUs;
  } catch (const std::exception&) {
    // The estimate is optional; the decode reports a real failure.
  }
  sherpa::AudioDecodeConfig config;
  config.targetSampleRate = 0;
  config.forceMono = false;
  config.maxChannels = 2;
  // One flag the decoder watches: the caller's cancel, or this driver's stop
  // (the accumulator is done, or a chunk failed).
  std::atomic<bool> stop{false};
  bool stoppedByUs = false;
  Status infoStatus = Status::Ok();
  bool gotInfo = false;
  int outChannels = 1;
  try {
    sherpa::decodeFile(
        path.c_str(), config,
        [&](const float* data, int frames) {
          if (stop.load()) return;
          if (cancel != nullptr && cancel->load()) {
            stop.store(true);
            return;
          }
          if (!gotInfo) return;
          if (!onChunk(data, frames)) {
            stoppedByUs = true;
            stop.store(true);
          }
        },
        nullptr,
        [&](int rate, int channels) {
          outChannels = std::min(std::max(channels, 1), config.maxChannels);
          infoStatus = onInfo(rate, outChannels, durationUs);
          gotInfo = infoStatus.ok;
          if (!gotInfo) stop.store(true);
        },
        stop);
  } catch (const std::exception& e) {
    if (!infoStatus.ok) return infoStatus;
    if (stoppedByUs || (cancel != nullptr && cancel->load())) return Status::Ok();
    // The inner decode code (e.g. DECODE_NOT_FOUND) stays in the message as a diagnostic.
    std::string detail = e.what();
    if (const auto* coded = dynamic_cast<const SoCodedError*>(&e)) {
      detail = coded->code() + ": " + detail;
    }
    return Status::Fail(kErrPeaksSource, std::string("decode ") + path + ": " + detail);
  }
  if (!infoStatus.ok) return infoStatus;
  return Status::Ok();
}

}  // namespace

void InstallPeaksFileDecoder() { SetFileStream(StreamFile); }

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
