#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "core/DecodedFrameCache.h"
#include "core/PacketSource.h"
#include "core/Timeline.h"
#include "decode/DecoderBackend.h"

namespace sherpa_onnx {
namespace video {

class DecodeSession {
 public:
  DecodeSession(std::string bufferId, PacketSource* source,
                const Timeline* timeline,
                std::shared_ptr<DecodedFrameCache> cache,
                std::shared_ptr<DecoderBackend> decoder);

  void SetGenerationSource(std::function<uint64_t()> fn);
  void SetTrack(const VideoTrackInfo& track) { track_ = track; }
  void MarkConfigured() { configured_ = true; }
  /** Name of the decoder behind this session; used in error messages. */
  void SetDecoderName(std::string name) { decoderName_ = std::move(name); }
  bool IsReclaimed() const {
    return decoder_ && decoder_->IsReclaimed();
  }

  /** Range of the NV12 the decoder behind this session hands out. */
  ColorRange OutputRange() const {
    return decoder_ ? decoder_->OutputRange(track_) : track_.range;
  }
  bool KeepsHdrTransfer() const {
    return decoder_ ? decoder_->KeepsHdrTransfer(track_) : true;
  }

  Result<VideoFrameLease> SeekAndAcquire(const FrameRequest& req);

  Status Flush();
  int64_t lastDecodeIndex() const { return lastDecodeIndex_; }
  int flushCount() const;
  int submitCount() const;
  bool sameGopReuse() const { return sameGopReuse_; }

 private:
  Status EnsureConfigured();
  Status SeekToKeyframe(int64_t keyPres);
  Status DecodeThrough(int64_t targetPres, bool cacheAlongWay);
  Status DrainToCache(bool cacheAlongWay, int64_t targetPres);
  Status DrainUntilCached(int64_t targetPres, bool cacheAlongWay);
  Status TrySubmitLookahead();
  /** Submit that waits (draining output) while the decoder's input is full. */
  Status SubmitBlocking(const EncodedPacket& pkt, bool cacheAlongWay,
                        int64_t targetPres);
  Status InsertDecoded(const DecodedRawFrame& raw, bool cacheAlongWay,
                       int64_t targetPres);
  int64_t PresentationOf(const DecodedRawFrame& raw) const;
  /** True once the decoder emitted `pres` since the last flush. */
  bool Emitted(int64_t pres) const;
  void MarkEmitted(int64_t pres);
  static CacheKey StoredNv12Key(int64_t pres);
  /** May move `source` into `out` when the request needs no conversion. */
  Status MaybeConvert(VideoFrameLease* source, const FrameRequest& req,
                      VideoFrameLease* out);
  /** Converts if requested; drops the source frame for read-once requests. */
  Result<VideoFrameLease> Deliver(VideoFrameLease nv12, const CacheKey& stored,
                                  const FrameRequest& req);

  std::string bufferId_;
  PacketSource* source_ = nullptr;
  const Timeline* timeline_ = nullptr;
  std::shared_ptr<DecodedFrameCache> cache_;
  std::shared_ptr<DecoderBackend> decoder_;
  VideoTrackInfo track_;
  std::function<uint64_t()> generationFn_;
  uint64_t generationAtStart_ = 0;
  int64_t lastDecodeIndex_ = -1;
  int64_t lastKeyframePres_ = -1;
  // Frames the decoder emitted since the last flush (by presentation index).
  // An emitted frame is not emitted again until the next seek. Output order
  // is not assumed: VideoToolbox emits B-frame streams in decode order.
  std::vector<bool> emitted_;
  // The frame the current SeekAndAcquire returns. It is pinned as soon as it
  // is decoded so frames emitted after it cannot evict it before it is read.
  int64_t pinPres_ = -1;
  VideoFrameLease targetPin_;
  // False during a read-once request: frames behind the target are not cached.
  bool retainAlong_ = true;
  bool configured_ = false;
  bool sameGopReuse_ = false;
  std::string decoderName_;
  // Frames the decoder handed out over the whole session (not reset by seeks).
  int64_t framesProduced_ = 0;
};

}  // namespace video
}  // namespace sherpa_onnx
