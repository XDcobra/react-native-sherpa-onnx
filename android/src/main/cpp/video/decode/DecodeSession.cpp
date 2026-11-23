#include "decode/DecodeSession.h"

#include "VideoLog.h"
#include "core/ColorConvert.h"

namespace sherpa_onnx {
namespace video {

DecodeSession::DecodeSession(std::string bufferId, PacketSource* source,
                             const Timeline* timeline,
                             std::shared_ptr<DecodedFrameCache> cache,
                             std::shared_ptr<DecoderBackend> decoder)
    : bufferId_(std::move(bufferId)),
      source_(source),
      timeline_(timeline),
      cache_(std::move(cache)),
      decoder_(std::move(decoder)) {
  if (source_) {
    track_ = source_->track();
  }
}

void DecodeSession::SetGenerationSource(std::function<uint64_t()> fn) {
  generationFn_ = std::move(fn);
  generationAtStart_ = generationFn_ ? generationFn_() : 0;
}

int DecodeSession::flushCount() const {
  return decoder_ ? decoder_->flushCount() : 0;
}

int DecodeSession::submitCount() const {
  return decoder_ ? decoder_->submitCount() : 0;
}

Status DecodeSession::EnsureConfigured() {
  if (configured_ || decoder_ == nullptr) {
    return configured_ ? Status::Ok()
                       : Status::Fail(kErrDecoderUnavailable, "no decoder");
  }
  auto st = decoder_->Configure(track_);
  if (st.ok) {
    configured_ = true;
  }
  return st;
}

Status DecodeSession::Flush() {
  sameGopReuse_ = false;
  lastDecodeIndex_ = -1;
  lastKeyframePres_ = -1;
  emitted_.clear();
  if (decoder_) {
    return decoder_->Flush();
  }
  return Status::Ok();
}

CacheKey DecodeSession::StoredNv12Key(int64_t pres) {
  CacheKey k;
  k.presentationIndex = pres;
  k.maxSideBucket = 0;
  k.format = VideoPixelFormat::Nv12;
  return k;
}

bool DecodeSession::Emitted(int64_t pres) const {
  return pres >= 0 && static_cast<size_t>(pres) < emitted_.size() &&
         emitted_[static_cast<size_t>(pres)];
}

void DecodeSession::MarkEmitted(int64_t pres) {
  if (pres < 0) {
    return;
  }
  if (static_cast<size_t>(pres) >= emitted_.size()) {
    emitted_.resize(static_cast<size_t>(pres) + 1, false);
  }
  emitted_[static_cast<size_t>(pres)] = true;
}

int64_t DecodeSession::PresentationOf(const DecodedRawFrame& raw) const {
  if (raw.presentationIndex >= 0) {
    return raw.presentationIndex;
  }
  if (timeline_ == nullptr) {
    return -1;
  }
  return timeline_->SampleAtPts(raw.ptsUs);
}

Status DecodeSession::InsertDecoded(const DecodedRawFrame& raw,
                                    bool cacheAlongWay, int64_t targetPres) {
  ++framesProduced_;
  const int64_t pres = PresentationOf(raw);
  const bool isTarget = pres == targetPres || pres == pinPres_;
  VIDEO_LOGI(
      "video.decode drain rawPres=%lld ptsUs=%lld mapped=%lld target=%lld "
      "along=%d",
      static_cast<long long>(raw.presentationIndex),
      static_cast<long long>(raw.ptsUs), static_cast<long long>(pres),
      static_cast<long long>(targetPres), cacheAlongWay ? 1 : 0);
  if (pres < 0) {
    VIDEO_LOGW("video.decode drain unmapped ptsUs=%lld target=%lld",
               static_cast<long long>(raw.ptsUs),
               static_cast<long long>(targetPres));
    return Status::Ok();
  }
  MarkEmitted(pres);
  if (!isTarget && !cacheAlongWay) {
    return Status::Ok();
  }
  // A read-once (forward) reader never asks for frames behind its target:
  // the decode from the keyframe (which a seek only needs emitted) up to a
  // range start, or the same frames again after a seek.
  if (!retainAlong_ && pinPres_ >= 0 && pres < pinPres_) {
    return Status::Ok();
  }
  CacheKey k = StoredNv12Key(pres);
  // The frame is stored with the encoding of the decoder that produced it: a
  // later decoder (midstream fallback) may deliver another range.
  YuvEncoding encoding;
  encoding.matrix = track_.matrix;
  encoding.range = OutputRange();
  auto st = cache_->InsertNv12(k, raw.view, raw.ptsUs, encoding);
  if (!st.ok) {
    // A dropped look-ahead frame is decoded again when it is requested.
    return isTarget ? st : Status::Ok();
  }
  if (pres == pinPres_) {
    auto pinned = cache_->Lookup(k);
    if (!pinned.ok()) {
      return pinned.status;
    }
    targetPin_ = std::move(pinned.value);
  }
  return Status::Ok();
}

Status DecodeSession::DrainToCache(bool cacheAlongWay, int64_t targetPres) {
  if (decoder_ == nullptr || cache_ == nullptr) {
    return Status::Ok();
  }
  DecodedRawFrame raw;
  while (decoder_->Receive(&raw)) {
    if (generationFn_ && generationFn_() != generationAtStart_) {
      return Status::Fail(kErrCancelled, "buffer released mid-decode");
    }
    auto st = InsertDecoded(raw, cacheAlongWay, targetPres);
    if (!st.ok) {
      return st;
    }
  }
  return Status::Ok();
}

Status DecodeSession::SubmitBlocking(const EncodedPacket& pkt,
                                     bool cacheAlongWay, int64_t targetPres) {
  constexpr int64_t kInputWaitUs = 20000;
  constexpr int kInputWaitTries = 100;
  for (int i = 0; i < kInputWaitTries; ++i) {
    auto st = decoder_->Submit(pkt);
    if (st.ok || st.errorCode != kErrTryAgain) {
      return st;
    }
    // The decoder's input queue is full: it frees a slot by emitting a frame.
    if (generationFn_ && generationFn_() != generationAtStart_) {
      return Status::Fail(kErrCancelled, "buffer released mid-decode");
    }
    DecodedRawFrame raw;
    if (decoder_->ReceiveWait(&raw, kInputWaitUs)) {
      st = InsertDecoded(raw, cacheAlongWay, targetPres);
      if (!st.ok) {
        return st;
      }
    }
    st = DrainToCache(cacheAlongWay, targetPres);
    if (!st.ok) {
      return st;
    }
  }
  return Status::Fail(kErrDecodeFailed, "decoder input stayed full");
}

Status DecodeSession::TrySubmitLookahead() {
  if (source_ == nullptr || timeline_ == nullptr || decoder_ == nullptr) {
    return Status::Fail(kErrInvalidArgument, "lookahead");
  }
  const int64_t n = timeline_->frameCount();
  const int64_t next = lastDecodeIndex_ + 1;
  if (next < 0 || next >= n) {
    return Status::Fail(kErrFrameOutOfRange, "lookahead eof");
  }
  EncodedPacket pkt;
  auto st = source_->ReadPacket(next, &pkt);
  if (!st.ok) {
    return st;
  }
  st = decoder_->Submit(pkt);
  if (!st.ok) {
    return st;
  }
  lastDecodeIndex_ = next;
  VIDEO_LOGI("video.decode lookahead dec=%lld submits=%d",
             static_cast<long long>(next), decoder_->submitCount());
  return Status::Ok();
}

Status DecodeSession::DrainUntilCached(int64_t targetPres, bool cacheAlongWay) {
  auto st = DrainToCache(cacheAlongWay, targetPres);
  if (!st.ok) {
    return st;
  }
  if (Emitted(targetPres)) {
    return Status::Ok();
  }
  constexpr int64_t kOutputWaitUs = 20000;
  constexpr int kOutputWaitTries = 100;
  // A decoder with a reorder or thread delay (ffmpeg FF_THREAD_FRAME, a
  // MediaCodec decoder behind a B-frame stream) emits nothing until it has
  // been fed several packets past the target. The bound is the decoder's own
  // input queue (Submit answers kErrTryAgain when it is full); this cap only
  // stops a decoder that never emits from being fed the whole stream.
  constexpr int kMaxLookahead = 64;
  int lookaheads = 0;
  bool signaledEnd = false;
  int waits = 0;
  VIDEO_LOGI(
      "video.decode wait-output target=%lld submits=%d cached=%d",
      static_cast<long long>(targetPres),
      decoder_ ? decoder_->submitCount() : 0,
      cache_ ? cache_->cachedCount() : 0);
  for (int i = 0; i < kOutputWaitTries; ++i) {
    if (generationFn_ && generationFn_() != generationAtStart_) {
      return Status::Fail(kErrCancelled, "buffer released mid-decode");
    }
    // Feed before waiting: waiting on a decoder that holds frames back only
    // burns the timeout, the next packet is what makes it emit.
    while (!signaledEnd && lookaheads < kMaxLookahead && !Emitted(targetPres)) {
      auto look = TrySubmitLookahead();
      if (look.ok) {
        ++lookaheads;
        st = DrainToCache(cacheAlongWay, targetPres);
        if (!st.ok) {
          return st;
        }
        continue;
      }
      if (look.errorCode == kErrTryAgain) {
        break;  // input queue full: wait for output
      }
      if (look.errorCode != kErrFrameOutOfRange) {
        return look;
      }
      VIDEO_LOGI("video.decode signal-end target=%lld submits=%d",
                 static_cast<long long>(targetPres),
                 decoder_ ? decoder_->submitCount() : 0);
      st = decoder_->SignalEnd();
      if (!st.ok) {
        return st;
      }
      signaledEnd = true;
      st = DrainToCache(cacheAlongWay, targetPres);
      if (!st.ok) {
        return st;
      }
    }
    if (Emitted(targetPres)) {
      VIDEO_LOGI("video.decode wait-output hit target=%lld tries=%d waits=%d",
                 static_cast<long long>(targetPres), i + 1, waits);
      return Status::Ok();
    }
    DecodedRawFrame raw;
    ++waits;
    if (decoder_->ReceiveWait(&raw, kOutputWaitUs)) {
      st = InsertDecoded(raw, cacheAlongWay, targetPres);
      if (!st.ok) {
        return st;
      }
    }
    if (Emitted(targetPres)) {
      VIDEO_LOGI("video.decode wait-output hit target=%lld tries=%d waits=%d",
                 static_cast<long long>(targetPres), i + 1, waits);
      return Status::Ok();
    }
  }
  VIDEO_LOGW(
      "video.decode wait-output timeout target=%lld cached=%d submits=%d "
      "lookaheads=%d",
      static_cast<long long>(targetPres),
      cache_ ? cache_->cachedCount() : 0,
      decoder_ ? decoder_->submitCount() : 0, lookaheads);
  const std::string who =
      decoderName_.empty() ? std::string("decoder") : "decoder " + decoderName_;
  if (framesProduced_ == 0) {
    // Not one frame out of a stream the decoder accepted: it cannot decode
    // this stream (profile, bit depth or size outside what it supports).
    return Status::Fail(
        kErrCodecUnsupported,
        who + " cannot decode this stream: no frame after " +
            std::to_string(decoder_ ? decoder_->submitCount() : 0) +
            " packets");
  }
  return Status::Fail(kErrDecodeFailed,
                      who + " produced no frame for the requested time");
}

Status DecodeSession::SeekToKeyframe(int64_t keyPres) {
  const int64_t keyDec = timeline_->DecodeIndexOf(keyPres);
  sameGopReuse_ = false;
  auto st = decoder_->Flush();
  if (!st.ok) {
    return st;
  }
  lastDecodeIndex_ = -1;
  lastKeyframePres_ = keyPres;
  emitted_.clear();
  EncodedPacket pkt;
  st = source_->ReadPacket(keyDec, &pkt);
  if (!st.ok) {
    return st;
  }
  st = SubmitBlocking(pkt, true, keyPres);
  if (!st.ok) {
    return st;
  }
  lastDecodeIndex_ = keyDec;
  return DrainUntilCached(keyPres, true);
}

Status DecodeSession::DecodeThrough(int64_t targetPres, bool cacheAlongWay) {
  const int64_t targetDec = timeline_->DecodeIndexOf(targetPres);
  for (int64_t d = lastDecodeIndex_ + 1; d <= targetDec; ++d) {
    if (generationFn_ && generationFn_() != generationAtStart_) {
      return Status::Fail(kErrCancelled, "buffer released mid-decode");
    }
    EncodedPacket pkt;
    auto st = source_->ReadPacket(d, &pkt);
    if (!st.ok) {
      return st;
    }
    st = SubmitBlocking(pkt, cacheAlongWay, targetPres);
    if (!st.ok) {
      return st;
    }
    lastDecodeIndex_ = d;
    st = DrainToCache(cacheAlongWay, targetPres);
    if (!st.ok) {
      return st;
    }
  }
  return DrainUntilCached(targetPres, cacheAlongWay);
}

Result<VideoFrameLease> DecodeSession::SeekAndAcquire(const FrameRequest& req) {
  Result<VideoFrameLease> r;
  if (source_ == nullptr || timeline_ == nullptr || cache_ == nullptr ||
      decoder_ == nullptr) {
    r.status = Status::Fail(kErrInvalidArgument, "DecodeSession");
    return r;
  }
  auto st = EnsureConfigured();
  if (!st.ok) {
    r.status = st;
    return r;
  }
  if (generationFn_) {
    generationAtStart_ = generationFn_();
  }
  if (timeline_->frameCount() <= 0) {
    r.status = Status::Fail(kErrFrameOutOfRange, "empty");
    return r;
  }
  int64_t pres = timeline_->SampleAtPts(req.ptsUs);
  if (pres < 0) {
    r.status = Status::Fail(kErrFrameOutOfRange, "pts");
    return r;
  }
  if (req.mode == SeekMode::Keyframe) {
    pres = timeline_->KeyframeAtOrBefore(pres);
  } else if (req.mode == SeekMode::ClosestKeyframe) {
    pres = timeline_->ClosestKeyframe(req.ptsUs);
  }
  SampleEntry target;
  st = timeline_->Get(pres, &target);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  if (req.mode == SeekMode::Accurate && target.ptsUs != req.ptsUs) {
    // Accurate returns the frame covering pts (SampleAtPts), not an exact
    // sample timestamp match when VFR has gaps.
  }

  // Full-size NV12 is stored under bucket 0; derived sizes convert later.
  CacheKey stored = StoredNv12Key(pres);
  auto hit = cache_->Lookup(stored);
  if (hit.ok() && hit.value.valid()) {
    VIDEO_LOGI("video.decode cache hit idx=%lld",
               static_cast<long long>(pres));
    return Deliver(std::move(hit.value), stored, req);
  }

  // Pin the target the moment it is decoded; released on every return.
  struct TargetPinScope {
    DecodeSession* s;
    ~TargetPinScope() {
      s->targetPin_ = VideoFrameLease();
      s->pinPres_ = -1;
      s->retainAlong_ = true;
    }
  } pinScope{this};
  targetPin_ = VideoFrameLease();
  pinPres_ = pres;
  retainAlong_ = req.retainInCache;

  const int64_t keyPres = timeline_->KeyframeAtOrBefore(pres);
  const int64_t keyDec = timeline_->DecodeIndexOf(keyPres);
  // Keep feeding the decoder when it is positioned before the target: it has
  // been fed contiguously from lastKeyframePres_ and the next packet is at or
  // past the target's keyframe. Lookahead can leave lastDecodeIndex_ past the
  // target (DecodeThrough then only drains), and the pass may cross into the
  // next GOP without a flush. A target the decoder already emitted is not
  // emitted again, so if it is not cached any more the session seeks.
  const bool forward = lastKeyframePres_ >= 0 && lastDecodeIndex_ >= 0 &&
                       keyPres >= lastKeyframePres_ &&
                       keyDec <= lastDecodeIndex_ + 1 && !Emitted(pres);
  bool seeked = false;
  if (!forward) {
    VIDEO_LOGI("video.decode seek mode=%d target=%lld key=%lld emitted=%d",
               static_cast<int>(req.mode), static_cast<long long>(pres),
               static_cast<long long>(keyPres), Emitted(pres) ? 1 : 0);
    st = SeekToKeyframe(keyPres);
    if (!st.ok) {
      r.status = st;
      return r;
    }
    sameGopReuse_ = false;
    seeked = true;
  } else {
    sameGopReuse_ = true;
    lastKeyframePres_ = keyPres;
    VIDEO_LOGI("video.decode same-GOP forward idx=%lld",
               static_cast<long long>(pres));
  }

  const bool cacheAlong = true;
  if (req.mode == SeekMode::Keyframe && seeked) {
    // SeekToKeyframe already submitted the one key packet.
  } else {
    st = DecodeThrough(pres, cacheAlong);
    if (!st.ok) {
      r.status = st;
      return r;
    }
  }

  if (targetPin_.valid()) {
    hit.value = std::move(targetPin_);
    hit.status = Status::Ok();
  } else {
    hit = cache_->Lookup(stored);
  }
  if (!hit.ok() || !hit.value.valid()) {
    VIDEO_LOGE(
        "video.decode acquire miss idx=%lld ptsUs=%lld cached=%d submits=%d "
        "emitted=%d code=%s msg=%s",
        static_cast<long long>(pres), static_cast<long long>(req.ptsUs),
        cache_->cachedCount(), decoder_->submitCount(),
        Emitted(pres) ? 1 : 0, hit.status.errorCode.c_str(),
        hit.status.errorMessage.c_str());
    r.status = Status::Fail(kErrDecodeFailed, "decoded frame missing");
    return r;
  }
  if (req.mode == SeekMode::Accurate) {
    SampleEntry got;
    timeline_->Get(hit.value.view().frameIndex, &got);
    if (got.ptsUs != target.ptsUs) {
      r.status = Status::Fail(kErrDecodeFailed, "pts mismatch");
      return r;
    }
  }
  return Deliver(std::move(hit.value), stored, req);
}

Result<VideoFrameLease> DecodeSession::Deliver(VideoFrameLease nv12,
                                               const CacheKey& stored,
                                               const FrameRequest& req) {
  Result<VideoFrameLease> r;
  if (!req.retainInCache) {
    // Freed once `nv12` (or the caller's lease over it) is released.
    cache_->Discard(stored);
  }
  if (req.format == VideoPixelFormat::Nv12 && req.maxSide <= 0 &&
      !req.applyTransform) {
    r.value = std::move(nv12);
    return r;
  }
  VideoFrameLease converted;
  auto st = MaybeConvert(&nv12, req, &converted);
  if (!st.ok) {
    r.status = st;
    return r;
  }
  r.value = std::move(converted);
  return r;
}

Status DecodeSession::MaybeConvert(VideoFrameLease* source,
                                   const FrameRequest& req,
                                   VideoFrameLease* out) {
  if (source == nullptr || out == nullptr) {
    return Status::Fail(kErrInvalidArgument, "MaybeConvert");
  }
  const VideoFrameLease& nv12 = *source;
  Nv12View src;
  src.y.data = nv12.view().plane[0];
  src.y.stride = nv12.view().stride[0];
  src.uv.data = nv12.view().plane[1];
  src.uv.stride = nv12.view().stride[1];
  src.width = nv12.view().width;
  src.height = nv12.view().height;

  VideoTransform xf = req.applyTransform ? track_.transform : VideoTransform{};
  AlignedBuffer storage;
  VideoFrameView view;
  // The frame's own encoding, not the current decoder's: the frame may be a
  // cached one from a decoder that has since been replaced.
  const YuvEncoding encoding = nv12.view().encoding;
  auto st = ColorConvert::Convert(src, encoding, req.format, xf, req.maxSide,
                                  req.packed, &storage, &view);
  if (!st.ok) {
    return st;
  }
  view.ptsUs = nv12.view().ptsUs;
  view.frameIndex = nv12.view().frameIndex;
  view.encoding = encoding;  // a scaled / rotated copy reads like its source
  CacheKey k;
  k.presentationIndex = nv12.view().frameIndex;
  k.maxSideBucket = AnalysisSizeBucket(req.maxSide);
  k.format = req.format;
  k.applyTransform = req.applyTransform;
  k.packed = req.packed;
  if (req.retainInCache) {
    st = cache_->InsertView(k, view, view.ptsUs);
    if (st.ok) {
      auto leased = cache_->Lookup(k);
      if (leased.ok()) {
        *out = std::move(leased.value);
        return Status::Ok();
      }
    }
  }
  if (storage.data() == nullptr) {
    // Nothing to rotate, scale or repack: the view is the source frame, so
    // the source lease is the result.
    *out = std::move(*source);
    return Status::Ok();
  }
  // Not cached (read-once request, or the budget refused the derived copy):
  // return a lease over the temp buffer.
  struct TempPin : FramePin {
    AlignedBuffer buf;
  };
  auto pin = std::make_shared<TempPin>();
  pin->buf = std::move(storage);
  view.plane[0] = pin->buf.data();
  if (req.format == VideoPixelFormat::Nv12) {
    view.plane[1] =
        view.plane[0] + static_cast<size_t>(view.stride[0]) * view.height;
  }
  *out = VideoFrameLease(view, std::move(pin));
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx
