#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

#include "MemoryPressure.h"
#include "VideoTypes.h"
#include "audio/AudioTimeline.h"
#include "codec/CodecArbiter.h"
#include "codec/CodecTypes.h"
#include "core/DecodedFrameCache.h"
#include "core/PacketSource.h"
#include "core/Timeline.h"
#include "decode/DecodeSession.h"
#include "decode/DecoderPool.h"

namespace sherpa_onnx {
namespace video {

class VideoEntry {
 public:
  virtual ~VideoEntry() = default;

  const std::string& id() const { return id_; }
  VideoKind kind() const { return kind_; }
  uint64_t generation() const { return generation_.load(); }
  void BumpGeneration() { generation_.fetch_add(1); }

  virtual VideoBufferInfo Info() const = 0;
  virtual PacketSource* packets() = 0;
  virtual const Timeline* timeline() const = 0;
  virtual std::shared_ptr<DecodedFrameCache> cache() = 0;
  virtual VideoBufferState state() const = 0;
  virtual const AudioTrackInfo* audioTrack() const { return nullptr; }
  virtual const AudioTimeline* audioTimeline() const { return nullptr; }
  virtual Status ReadAudioPacket(int64_t index, EncodedPacket* out);
  /**
   * Index of the oldest audio packet the entry still holds; the audio
   * timeline's size when it holds none. A file holds all of them (0); a live
   * buffer drops its oldest audio with a ring that moves on or a maxSeconds
   * spool.
   */
  virtual int64_t OldestAudioPacketIndex() const { return 0; }

  void SetDecodePolicy(std::optional<sherpa_onnx::codec::Policy> p);
  std::optional<sherpa_onnx::codec::Policy> decodePolicy() const;
  const sherpa_onnx::codec::Decision& lastDecoderDecision() const {
    return lastDecision_;
  }
  Status lastStickyError() const { return lastStickyError_; }

  std::shared_ptr<DecodeSession> StickySession(
      std::optional<sherpa_onnx::codec::Policy> operation = std::nullopt);
  /**
   * Switch this buffer to the software (FFmpeg) decoder, once, after `cause`
   * showed the current decoder cannot decode the stream. Returns false when
   * the policy forbids it, the switch was already used, the session already
   * runs in software, or `cause` is not a decoder failure (cancel, range, ...).
   */
  bool TryMidstreamSoftwareFallback(const Status* cause = nullptr);
  /**
   * Opens the decoder again after `cause` showed that it lost its session (VideoToolbox
   * in the background). Returns true when the sticky session was dropped, so the next
   * `StickySession()` opens a new decoder; false for any other cause.
   */
  bool TryReopenAfterSessionLoss(const Status* cause);
  void DropStickySession();
  /**
   * Drops the unpinned decoded frames; on Critical also the sticky decode
   * session and the pool's idle decoders. Returns what was dropped.
   */
  MemoryPressureReport OnMemoryPressure(MemoryPressureLevel level);
  void FillCodecInfo(VideoBufferInfo* info) const;

 protected:
  std::string id_;
  VideoKind kind_ = VideoKind::Offline;
  std::atomic<uint64_t> generation_{1};
  std::shared_ptr<DecodedFrameCache> cache_;
  std::shared_ptr<DecodeSession> sticky_;
  std::shared_ptr<DecoderBackend> stickyDecoder_;
  sherpa_onnx::codec::Lease stickyLease_;
  sherpa_onnx::codec::Decision lastDecision_;
  sherpa_onnx::codec::Policy stickyPolicy_ =
      sherpa_onnx::codec::Policy::PreferHardware;
  std::optional<sherpa_onnx::codec::Policy> decodePolicy_;
  Status lastStickyError_;
  bool midstreamUsed_ = false;
  mutable std::mutex mu_;
};

/**
 * Media time of the first sample of the audio `entry` holds. While it holds the
 * stream's first packet, that is the first real sample (after the encoder
 * priming the container declares). A live buffer that dropped its first audio
 * holds it from its oldest packet on, decoded without the packet before it
 * (where the live tap starts, too). INT64_MIN when it holds no audio.
 */
int64_t HeldAudioStartUs(const VideoEntry& entry);

}  // namespace video
}  // namespace sherpa_onnx
