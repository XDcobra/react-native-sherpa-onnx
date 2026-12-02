#ifdef __ANDROID__

#include "platform/android/SurfaceTextureDecoder.h"

#include <media/NdkMediaError.h>
#include <media/NdkMediaFormat.h>

#include <chrono>
#include <cstring>
#include <vector>

#include "VideoLog.h"
#include "demux/BitstreamUtil.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/AsyncMediaCodec.h"

namespace sherpa_onnx {
namespace video {

/** The codec, shared with the frames it handed out, and its flush generation. */
struct SurfaceTextureDecoder::Codec {
  std::mutex mu;
  AMediaCodec* codec = nullptr;
  uint64_t generation = 0;
  // Asynchronous mode only: what the codec's callbacks announced. Replaced
  // only after the codec it serves was deleted.
  std::unique_ptr<CodecCallbackQueue> queue;
};

namespace {

/** One output buffer of the decoder, not yet rendered. */
struct PendingOutput {
  std::shared_ptr<SurfaceTextureDecoder::Codec> codec;
  size_t index = 0;
  uint64_t generation = 0;
  bool done = false;

  ~PendingOutput() {
    std::lock_guard<std::mutex> lock(codec->mu);
    if (!done && codec->codec != nullptr && codec->generation == generation) {
      AMediaCodec_releaseOutputBuffer(codec->codec, index, false);
    }
  }
};

}  // namespace

SurfaceTextureDecoder::SurfaceTextureDecoder(std::string codecName, ANativeWindow* window,
                                             bool callbacks)
    : name_(std::move(codecName)),
      window_(window),
      callbacks_(callbacks),
      codec_(std::make_shared<Codec>()) {}

SurfaceTextureDecoder::~SurfaceTextureDecoder() { Close(); }

Status SurfaceTextureDecoder::Configure(const VideoTrackInfo& track) {
  Close();
  if (name_.empty() || window_ == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "SurfaceTexture decoder needs a name and a window");
  }
  track_ = track;
  visibleWidth_ = track.codedWidth;
  visibleHeight_ = track.codedHeight;
  AMediaCodec* c = AMediaCodec_createCodecByName(name_.c_str());
  if (c == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, name_);
  }
  AMediaFormat* fmt = AMediaFormat_new();
  AMediaFormat_setString(fmt, AMEDIAFORMAT_KEY_MIME, VideoCodecMime(track.codec));
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_WIDTH, track.codedWidth);
  AMediaFormat_setInt32(fmt, AMEDIAFORMAT_KEY_HEIGHT, track.codedHeight);
  AMediaCodecDecoder::ApplyCsd(fmt, track.codec, track.codecConfig);
  // Close() deleted the previous codec, so no callback reaches the old queue.
  std::unique_ptr<CodecCallbackQueue> queue;
  if (callbacks_) {
    queue = std::make_unique<CodecCallbackQueue>();
    if (!InstallCodecCallbacks(c, queue.get())) queue.reset();
  }
  const media_status_t ms = AMediaCodec_configure(c, fmt, window_, nullptr, 0);
  AMediaFormat_delete(fmt);
  if (ms != AMEDIA_OK || AMediaCodec_start(c) != AMEDIA_OK) {
    AMediaCodec_delete(c);
    return Status::Fail(kErrDecoderUnavailable, "configure " + name_);
  }
  const bool async = queue != nullptr;
  {
    std::lock_guard<std::mutex> lock(codec_->mu);
    codec_->codec = c;
    codec_->queue = std::move(queue);
    ++codec_->generation;
  }
  VIDEO_LOGI("video.gpu st-decoder %s %dx%d%s", name_.c_str(), track.codedWidth,
             track.codedHeight, async ? " async" : "");
  return Status::Ok();
}

Status SurfaceTextureDecoder::Submit(const EncodedPacket& packet) {
  AMediaCodec* c = codec_->codec;
  if (c == nullptr) return Status::Fail(kErrDecoderUnavailable, "not configured");
  std::vector<uint8_t> annexb;
  const uint8_t* data = packet.payload.data();
  size_t size = packet.payload.size();
  bool converted = false;
  auto conv = BitstreamUtil::SampleToAnnexB(track_.codec, track_.codecConfig, data, size, &annexb,
                                            &converted);
  if (!conv.ok) return conv;
  if (converted) {
    data = annexb.data();
    size = annexb.size();
  }
  Pump(0);
  const ssize_t ix = DequeueInput(0);
  if (ix == AMEDIACODEC_INFO_TRY_AGAIN_LATER) return Status::Fail(kErrTryAgain, "input buffer");
  if (ix < 0) return Status::Fail(kErrDecodeFailed, "input buffer");
  size_t cap = 0;
  uint8_t* buf = AMediaCodec_getInputBuffer(c, static_cast<size_t>(ix), &cap);
  if (buf == nullptr || cap < size) {
    // The slot was dequeued: queue it empty, or the decoder loses an input
    // slot for every oversized packet.
    NoteQueued();
    AMediaCodec_queueInputBuffer(c, static_cast<size_t>(ix), 0, 0, 0, 0);
    return Status::Fail(kErrDecodeFailed, "input size");
  }
  std::memcpy(buf, data, size);
  const uint32_t flags = (packet.flags & kSampleKey) ? AMEDIACODEC_BUFFER_FLAG_KEY_FRAME : 0;
  NoteQueued();
  AMediaCodec_queueInputBuffer(c, static_cast<size_t>(ix), 0, size,
                               static_cast<uint64_t>(packet.ptsUs), flags);
  queued_ = true;
  ++submitCount_;
  return Status::Ok();
}

Status SurfaceTextureDecoder::SignalEnd() {
  AMediaCodec* c = codec_->codec;
  if (c == nullptr || endQueued_) return Status::Ok();
  // Wait for an input slot while collecting output (the decoder frees one by
  // emitting); bounded, a decoder that stops producing fails.
  for (int i = 0; i < 200; ++i) {
    Pump(0);
    const ssize_t ix = DequeueInput(10000);
    if (ix >= 0) {
      NoteQueued();
      AMediaCodec_queueInputBuffer(c, static_cast<size_t>(ix), 0, 0, 0,
                                   AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM);
      endQueued_ = true;
      return Status::Ok();
    }
  }
  return Status::Fail(kErrDecodeFailed, "eos input");
}

Status SurfaceTextureDecoder::Flush() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    out_.clear();  // stale frames release nothing (generation below)
  }
  std::lock_guard<std::mutex> lock(codec_->mu);
  ++codec_->generation;
  if (codec_->codec != nullptr && (queued_ || endQueued_)) {
    AMediaCodec_flush(codec_->codec);
    if (codec_->queue) {
      // Asynchronous mode: the indices announced before are invalid, and the
      // codec stays flushed until it is started again.
      codec_->queue->Clear();
      AMediaCodec_start(codec_->codec);
    }
  }
  queued_ = false;
  sawEos_ = false;
  endQueued_ = false;
  ++flushCount_;
  return Status::Ok();
}

void SurfaceTextureDecoder::ReadOutputFormat() {
  AMediaFormat* f = AMediaCodec_getOutputFormat(codec_->codec);
  if (f == nullptr) return;
  int32_t l = 0, t = 0, r = 0, b = 0;
  if (AMediaFormat_getInt32(f, "crop-left", &l) && AMediaFormat_getInt32(f, "crop-top", &t) &&
      AMediaFormat_getInt32(f, "crop-right", &r) && AMediaFormat_getInt32(f, "crop-bottom", &b) &&
      r >= l && b >= t) {
    visibleWidth_ = r - l + 1;
    visibleHeight_ = b - t + 1;
  }
  int32_t v = 0;
  outputStandard_ = AMediaFormat_getInt32(f, "color-standard", &v) ? v : 0;
  outputRange_ = AMediaFormat_getInt32(f, "color-range", &v) ? v : 0;
  outputTransfer_ = AMediaFormat_getInt32(f, "color-transfer", &v) ? v : 0;
  VIDEO_LOGI("video.gpu st-decoder %s output %s", name_.c_str(), AMediaFormat_toString(f));
  AMediaFormat_delete(f);
}

ssize_t SurfaceTextureDecoder::DequeueInput(int64_t timeoutUs) {
  CodecCallbackQueue* q = codec_->queue.get();
  if (q == nullptr) return AMediaCodec_dequeueInputBuffer(codec_->codec, timeoutUs);
  const int32_t ix = q->TakeInput(timeoutUs);
  return ix >= 0 ? ix : AMEDIACODEC_INFO_TRY_AGAIN_LATER;
}

void SurfaceTextureDecoder::NoteQueued() {
  if (codec_->queue) codec_->queue->NoteQueued();
}

void SurfaceTextureDecoder::Pump(int64_t timeoutUs) {
  AMediaCodec* c = codec_->codec;
  if (c == nullptr) return;
  CodecCallbackQueue* q = codec_->queue.get();
  int64_t wait = timeoutUs;
  for (int spin = 0; spin < 16; ++spin) {
    AMediaCodecBufferInfo info;
    ssize_t ix;
    if (q != nullptr) {
      CodecCallbackQueue::Output o;
      const auto kind = q->TakeOutput(wait, &o);
      if (kind == CodecCallbackQueue::Kind::Buffer) {
        ix = o.index;
        info.offset = 0;
        info.size = o.size;
        info.presentationTimeUs = o.ptsUs;
        info.flags = o.flags;
      } else if (kind == CodecCallbackQueue::Kind::FormatChanged) {
        ix = AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED;
      } else if (kind == CodecCallbackQueue::Kind::Error &&
                 (q->lastError() == 1100 || q->lastError() == 1101)) {
        ix = -q->lastError();  // insufficient resource / reclaimed, as below
      } else {
        ix = AMEDIACODEC_INFO_TRY_AGAIN_LATER;
      }
    } else {
      ix = AMediaCodec_dequeueOutputBuffer(c, &info, wait);
    }
    wait = 0;
    if (ix == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED) {
      ReadOutputFormat();
      continue;
    }
    if (ix == AMEDIACODEC_INFO_OUTPUT_BUFFERS_CHANGED) continue;
    if (ix == -1101 || ix == -1100) {
      reclaimed_ = true;
      return;
    }
    if (ix < 0) return;
    if ((info.flags & AMEDIACODEC_BUFFER_FLAG_END_OF_STREAM) != 0 && info.size <= 0) {
      AMediaCodec_releaseOutputBuffer(c, static_cast<size_t>(ix), false);
      sawEos_ = true;
      continue;
    }
    auto pending = std::make_shared<PendingOutput>();
    pending->codec = codec_;
    pending->index = static_cast<size_t>(ix);
    {
      std::lock_guard<std::mutex> lock(codec_->mu);
      pending->generation = codec_->generation;
    }
    DecodedRawFrame f;
    f.ptsUs = info.presentationTimeUs;
    f.bitDepth = track_.bitDepth > 0 ? track_.bitDepth : 8;
    f.view.width = visibleWidth_;
    f.view.height = visibleHeight_;
    f.gpuImage = pending;
    std::lock_guard<std::mutex> lock(mu_);
    out_.push_back(std::move(f));
  }
}

bool SurfaceTextureDecoder::Pop(DecodedRawFrame* out) {
  std::lock_guard<std::mutex> lock(mu_);
  if (out_.empty()) return false;
  *out = std::move(out_.front());
  out_.pop_front();
  return true;
}

bool SurfaceTextureDecoder::Receive(DecodedRawFrame* out) {
  if (Pop(out)) return true;
  Pump(0);
  return Pop(out);
}

bool SurfaceTextureDecoder::ReceiveWait(DecodedRawFrame* out, int64_t timeoutUs) {
  if (Pop(out)) return true;
  Pump(timeoutUs < 0 ? 0 : timeoutUs);
  return Pop(out);
}

Status SurfaceTextureDecoder::Render(const DecodedRawFrame& frame) {
  auto* p = static_cast<PendingOutput*>(frame.gpuImage.get());
  if (p == nullptr || p->codec != codec_) {
    return Status::Fail(kErrInvalidArgument, "not a frame of this decoder");
  }
  std::lock_guard<std::mutex> lock(codec_->mu);
  if (p->done || codec_->codec == nullptr || p->generation != codec_->generation) {
    return Status::Fail(kErrInvalidArgument, "stale frame");
  }
  p->done = true;
  const media_status_t ms = AMediaCodec_releaseOutputBuffer(codec_->codec, p->index, true);
  return ms == AMEDIA_OK ? Status::Ok() : Status::Fail(kErrDecodeFailed, "render");
}

void SurfaceTextureDecoder::Close() {
  {
    std::lock_guard<std::mutex> lock(mu_);
    out_.clear();
  }
  std::lock_guard<std::mutex> lock(codec_->mu);
  if (codec_->codec != nullptr) {
    AMediaCodec_stop(codec_->codec);
    AMediaCodec_delete(codec_->codec);
    codec_->codec = nullptr;
  }
  ++codec_->generation;
  queued_ = false;
  sawEos_ = false;
  endQueued_ = false;
}

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
