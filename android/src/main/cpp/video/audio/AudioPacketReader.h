#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "VideoTypes.h"
#include "audio/AudioTimeline.h"

namespace sherpa_onnx {
namespace video {

class VideoEntry;

class AudioPacketReader {
 public:
  explicit AudioPacketReader(std::shared_ptr<VideoEntry> entry);

  Status SeekTo(int64_t tUs);
  /** The packet the next `Next` reads. */
  int64_t nextIndex() const { return index_; }
  /** The next `Next` reads packet `index`. */
  void SetNextIndex(int64_t index) {
    index_ = index < 0 ? 0 : index;
    eos_ = false;
  }
  Result<EncodedPacket> Next(int timeoutMs);
  /**
   * After `Next` reported a packet the live ring dropped: moves to the oldest
   * packet the buffer still holds. False when there is none past it.
   */
  bool SkipEvicted();
  const AudioTrackInfo* track() const;
  bool eos() const { return eos_; }

 private:
  std::shared_ptr<VideoEntry> entry_;
  int64_t index_ = 0;
  bool eos_ = false;
};

}  // namespace video
}  // namespace sherpa_onnx
