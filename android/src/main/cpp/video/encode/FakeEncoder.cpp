#include "encode/FakeEncoder.h"

#include <algorithm>

namespace sherpa_onnx {
namespace video {

namespace {

/** Minimal Baseline avcC (SPS/PPS for 64×48). Muxer smoke tests only. */
const uint8_t kFakeAvcc[] = {
    0x01, 0x42, 0xC0, 0x1E, 0xFF, 0xE1, 0x00, 0x08, 0x67, 0x42, 0xC0, 0x1E,
    0xDA, 0x02, 0x80, 0x2D, 0x01, 0x00, 0x05, 0x68, 0xCE, 0x0F, 0xC8, 0x80,
};

}  // namespace

Status FakeEncoder::Configure(const VideoTrackInfo& track, int bitrate) {
  (void)bitrate;
  if (behaviour_.failConfigure) {
    return Status::Fail(kErrEncoderUnavailable, "fake configure failure");
  }
  if (track.codedWidth <= 0 || track.codedHeight <= 0) {
    return Status::Fail(kErrInvalidArgument, "encoder size");
  }
  track_ = track;
  configured_ = true;
  ended_ = false;
  encodeCount_ = 0;
  flushCount_ = 0;
  queued_.clear();
  pixelBuffers_.clear();
  inputPts_.clear();
  codecConfig_.clear();
  if (behaviour_.configAfterFrames == 0) {
    codecConfig_.assign(kFakeAvcc, kFakeAvcc + sizeof(kFakeAvcc));
  }
  return Status::Ok();
}

bool FakeEncoder::SetInputMode(EncoderInput mode) {
  if (configured_) {
    return false;
  }
  if ((mode == EncoderInput::Surface && !behaviour_.acceptSurface) ||
      (mode == EncoderInput::PixelBufferPool && !behaviour_.acceptPool)) {
    return false;
  }
  mode_ = mode;
  return true;
}

void* FakeEncoder::inputWindow() const {
  return configured_ && mode_ == EncoderInput::Surface
             ? const_cast<int*>(&windowToken_)
             : nullptr;
}

void* FakeEncoder::pixelBufferPool() const {
  return configured_ && mode_ == EncoderInput::PixelBufferPool
             ? const_cast<int*>(&poolToken_)
             : nullptr;
}

EncodedPacket FakeEncoder::MakePacket(int64_t ptsUs) {
  EncodedPacket pkt;
  pkt.ptsUs = ptsUs;
  pkt.dtsUs = ptsUs;
  if (encodeCount_ % keyInterval_ == 0) {
    pkt.flags = kSampleKey;
  }
  // 4-byte length + dummy IDR NAL (AVCC).
  pkt.payload = {0x00, 0x00, 0x00, 0x01, 0x65};
  ++encodeCount_;
  return pkt;
}

void FakeEncoder::MaybeConfig() {
  if (codecConfig_.empty() && behaviour_.configAfterFrames > 0 &&
      static_cast<int>(inputPts_.size()) >= behaviour_.configAfterFrames) {
    codecConfig_.assign(kFakeAvcc, kFakeAvcc + sizeof(kFakeAvcc));
  }
}

Status FakeEncoder::TakeFrame(int64_t ptsUs, std::vector<EncodedPacket>* out) {
  // Buffer input keeps today's fake (frames after Flush are accepted).
  if (ended_ && mode_ != EncoderInput::Buffers) {
    return Status::Fail(kErrComposeInternal, "frame after end of stream");
  }
  inputPts_.push_back(ptsUs);
  queued_.push_back(ptsUs);
  MaybeConfig();
  return DrainAvailable(out);
}

Status FakeEncoder::Encode(const RawFrame& frame,
                           std::vector<EncodedPacket>* out) {
  if (!configured_ || out == nullptr) {
    return Status::Fail(kErrEncodeFailed, "encoder");
  }
  if (mode_ != EncoderInput::Buffers) {
    return Status::Fail(kErrComposeInternal, "Encode needs buffer input");
  }
  if (frame.nv12.width <= 0 || frame.nv12.height <= 0 ||
      frame.nv12.y.data == nullptr) {
    return Status::Fail(kErrInvalidArgument, "empty nv12");
  }
  return TakeFrame(frame.ptsUs, out);
}

Status FakeEncoder::PresentForTest(int64_t ptsUs) {
  if (!configured_ || mode_ != EncoderInput::Surface) {
    return Status::Fail(kErrComposeInternal, "present without a surface");
  }
  return TakeFrame(ptsUs, nullptr);
}

Status FakeEncoder::EncodePixelBuffer(void* pixelBuffer, int64_t ptsUs,
                                      std::vector<EncodedPacket>* out) {
  if (!configured_ || mode_ != EncoderInput::PixelBufferPool) {
    return Status::Fail(kErrComposeInternal, "EncodePixelBuffer needs pool input");
  }
  if (pixelBuffer == nullptr) {
    return Status::Fail(kErrInvalidArgument, "no pixel buffer");
  }
  pixelBuffers_.push_back(pixelBuffer);
  return TakeFrame(ptsUs, out);
}

Status FakeEncoder::DrainAvailable(std::vector<EncodedPacket>* out) {
  if (!configured_) {
    return Status::Fail(kErrEncodeFailed, "encoder");
  }
  // Buffer input drains inside Encode with no lag (today's fake).
  const size_t lag = mode_ == EncoderInput::Buffers
                         ? 0
                         : static_cast<size_t>(std::max(0, behaviour_.outputLag));
  while (out != nullptr && queued_.size() > lag) {
    out->push_back(MakePacket(queued_.front()));
    queued_.pop_front();
  }
  return Status::Ok();
}

Status FakeEncoder::Flush(std::vector<EncodedPacket>* out) {
  if (!configured_) {
    return Status::Fail(kErrEncodeFailed, "encoder");
  }
  ++flushCount_;
  ended_ = true;
  if (codecConfig_.empty() && behaviour_.configAfterFrames != 0) {
    codecConfig_.assign(kFakeAvcc, kFakeAvcc + sizeof(kFakeAvcc));
  }
  while (out != nullptr && !queued_.empty()) {
    out->push_back(MakePacket(queued_.front()));
    queued_.pop_front();
  }
  return Status::Ok();
}

void FakeEncoder::Close() {
  configured_ = false;
  queued_.clear();
}

}  // namespace video
}  // namespace sherpa_onnx
