#include "mix/MixFileDecode.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <unistd.h>

#include "PaOfflineEntry.h"
#include "core/Uuid.h"
#include "common/SoError.h"
#include "jni/audio/AudioDecodeSession.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

namespace {

Status DecodeFileForMix(const std::string& path, int sampleRate, int maxChannels,
                        const std::string& spoolDir, std::atomic<bool>* cancel,
                        std::shared_ptr<SourceData>* out) {
  const std::string spool = spoolDir + "/mix_f_" + UuidV4() + ".f32";
  FILE* f = std::fopen(spool.c_str(), "wb");
  if (f == nullptr) return Status::Fail(kErrSpoolIo, "open mix spool");
  sherpa::AudioDecodeConfig config;
  config.targetSampleRate = sampleRate;
  config.forceMono = false;
  config.maxChannels = maxChannels;
  int srcChannels = 0;
  int64_t frames = 0;
  bool writeFailed = false;
  std::atomic<bool> never{false};
  std::atomic<bool>& flag = cancel != nullptr ? *cancel : never;
  try {
    sherpa::decodeFile(
        path.c_str(), config,
        [&](const float* data, int count) {
          if (writeFailed) return;
          // The decoder counts frames; each carries the channels it was told to keep.
          const size_t floats =
              static_cast<size_t>(count) *
              static_cast<size_t>(std::clamp(std::min(srcChannels, maxChannels), 1, 2));
          if (std::fwrite(data, sizeof(float), floats, f) != floats) {
            writeFailed = true;
          }
          frames += count;
        },
        nullptr, [&](int, int ch) { srcChannels = ch; }, flag);
  } catch (const std::exception& e) {
    std::fclose(f);
    ::unlink(spool.c_str());
    if (flag.load()) return Status::Fail(kErrCancelled, "decode " + path);
    // The inner decode code (e.g. DECODE_NOT_FOUND) stays in the message as a diagnostic.
    std::string detail = e.what();
    if (const auto* coded = dynamic_cast<const SoCodedError*>(&e)) {
      detail = coded->code() + ": " + detail;
    }
    return Status::Fail(kErrMixSourceFailed, std::string("decode ") + path + ": " + detail);
  }
  std::fclose(f);
  if (flag.load()) {
    ::unlink(spool.c_str());
    return Status::Fail(kErrCancelled, "decode " + path);
  }
  const int ch = std::clamp(std::min(srcChannels, maxChannels), 1, 2);
  if (writeFailed || frames <= 0) {
    ::unlink(spool.c_str());
    return Status::Fail(kErrMixSourceFailed, "decode " + path + ": no audio");
  }
  auto src = std::make_shared<SourceData>();
  src->mapped = PaMmapRegion::mapFile(spool, 0, true);
  if (!src->mapped) {
    ::unlink(spool.c_str());
    return Status::Fail(kErrMixSourceFailed, "map " + path);
  }
  src->sampleRate = sampleRate;
  src->channels = ch;
  src->frames = frames;
  src->data = src->mapped->floatPtr();
  src->sourceEndUs = src->frames * 1000000LL / sampleRate;
  *out = std::move(src);
  return Status::Ok();
}

}  // namespace

void InstallMixFileDecoder() { SourceStore::SetFileDecoder(DecodeFileForMix); }

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
