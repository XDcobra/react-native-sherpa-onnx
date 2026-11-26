#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <unordered_set>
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
  // A frame is named by its timeline pts across the steps of a decode, not by
  // its presentation index: in a live buffer that still records, a late
  // B-frame moves the frames after it one index up, also while a decode runs.
  // Decode indices (the order the packets came in) do not move.
  Status EnsureConfigured();
  Status SeekToKeyframe(int64_t keyDec, int64_t keyPtsUs);
  Status DecodeThrough(int64_t targetDec, int64_t targetPtsUs,
                       bool cacheAlongWay);
  Status DrainToCache(bool cacheAlongWay, int64_t targetPtsUs);
  Status DrainUntilCached(int64_t targetPtsUs, bool cacheAlongWay);
  Status TrySubmitLookahead();
  /** Submit that waits (draining output) while the decoder's input is full. */
  Status SubmitBlocking(const EncodedPacket& pkt, bool cacheAlongWay,
                        int64_t targetPtsUs);
  Status InsertDecoded(const DecodedRawFrame& raw, bool cacheAlongWay,
                       int64_t targetPtsUs);
  /** The decoded frame's presentation index now and its timeline pts. */
  bool MapDecoded(const DecodedRawFrame& raw, int64_t* pres,
                  int64_t* ptsUs) const;
  /** True once the decoder emitted the frame at `ptsUs` since the last flush. */
  bool Emitted(int64_t ptsUs) const;
  void MarkEmitted(int64_t ptsUs);
  static CacheKey StoredNv12Key(int64_t pres, int64_t ptsUs);
  /**
   * May move `source` into `out` when the request needs no conversion.
   * `stored`: the key `source` is cached under.
   */
  Status MaybeConvert(VideoFrameLease* source, const CacheKey& stored,
                      const FrameRequest& req, VideoFrameLease* out);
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
  // The keyframe the decoder was last fed from (its pts), if any.
  bool haveLastKeyframe_ = false;
  // The decoder was told the stream ended (to emit the frames it held back at
  // the last packet). It takes no packet until the next flush: the tail of a
  // live buffer that records grows after that.
  bool endSignaled_ = false;
  int64_t lastKeyframePtsUs_ = 0;
  // Frames the decoder emitted since the last flush (by timeline pts). An
  // emitted frame is not emitted again until the next seek. Output order is
  // not assumed: VideoToolbox emits B-frame streams in decode order.
  std::unordered_set<int64_t> emittedPts_;
  // The frame the current SeekAndAcquire returns (its timeline pts). It is
  // pinned as soon as it is decoded so frames emitted after it cannot evict
  // it before it is read.
  bool havePin_ = false;
  int64_t pinPtsUs_ = 0;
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
