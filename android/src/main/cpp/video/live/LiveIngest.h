#pragma once

#include <string>

#include "VideoTypes.h"
#include "live/LiveVideoEntry.h"

namespace sherpa_onnx {
namespace video {

enum class IngestPacing { Realtime, AsFast };

struct LiveIngestOptions {
  IngestPacing pacing = IngestPacing::AsFast;
  bool includeAudio = true;
};

class LiveIngest {
 public:
  /**
   * File → live packet remux (no transcode). Requires FFmpeg. Runs on the
   * caller's thread (the bridges call it on a worker). One ingest per buffer
   * at a time (VIDEO_INVALID_STATE otherwise). A finalize while it runs stops
   * it with OK (the packets in so far stay); a release stops it with
   * VIDEO_BUFFER_NOT_FOUND.
   */
  static Status Run(const std::string& path, LiveVideoEntry* live,
                    const LiveIngestOptions& opts);
};

}  // namespace video
}  // namespace sherpa_onnx
