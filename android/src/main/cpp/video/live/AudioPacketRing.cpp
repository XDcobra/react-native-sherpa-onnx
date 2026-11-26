#include "live/AudioPacketRing.h"

#include <algorithm>

namespace sherpa_onnx {
namespace video {

void AudioPacketRing::Configure(int64_t ringSeconds, int64_t ringMaxBytes) {
  std::lock_guard<std::mutex> lock(mu_);
  ringSeconds_ = ringSeconds > 0 ? ringSeconds : 10;
  ringMaxBytes_ = ringMaxBytes > 0 ? ringMaxBytes : 8LL * 1024 * 1024;
}

void AudioPacketRing::Clear() {
  std::lock_guard<std::mutex> lock(mu_);
  packets_.clear();
  firstIndex_ = 0;
  bytes_ = 0;
}

int64_t AudioPacketRing::firstIndex() const {
  std::lock_guard<std::mutex> lock(mu_);
  return firstIndex_;
}

int64_t AudioPacketRing::lastIndex() const {
  std::lock_guard<std::mutex> lock(mu_);
  if (packets_.empty()) return firstIndex_ - 1;
  return firstIndex_ + static_cast<int64_t>(packets_.size()) - 1;
}

TimeRange AudioPacketRing::rangeUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  TimeRange r;
  if (packets_.empty()) return r;
  r.startUs = packets_.front().ptsUs;
  r.endUs = packets_.back().ptsUs;
  return r;
}

bool AudioPacketRing::Contains(int64_t index) const {
  std::lock_guard<std::mutex> lock(mu_);
  return index >= firstIndex_ &&
         index < firstIndex_ + static_cast<int64_t>(packets_.size());
}

Status AudioPacketRing::Read(int64_t index, EncodedPacket* out) const {
  std::lock_guard<std::mutex> lock(mu_);
  if (out == nullptr || index < firstIndex_ ||
      index >= firstIndex_ + static_cast<int64_t>(packets_.size())) {
    return Status::Fail(kErrFrameEvicted, "audio not in ring");
  }
  *out = packets_[static_cast<size_t>(index - firstIndex_)];
  return Status::Ok();
}

Status AudioPacketRing::Append(const EncodedPacket& pkt, AudioTimeline* timeline) {
  std::lock_guard<std::mutex> lock(mu_);
  packets_.push_back(pkt);
  bytes_ += static_cast<int64_t>(pkt.payload.size());
  if (timeline) {
    AudioPacketEntry e;
    e.ptsUs = pkt.ptsUs;
    e.durationUs = static_cast<int32_t>(std::max<int64_t>(pkt.durationUs, 0));
    e.size = static_cast<uint32_t>(pkt.payload.size());
    timeline->Append(e);
  }
  // The byte cap is hard; the time window is ringSeconds back from the newest
  // packet, with the pre-roll of its first packet (as EvictBefore keeps it).
  while (!packets_.empty() && bytes_ > ringMaxBytes_) {
    DropFrontLocked();
  }
  DropBeforeLocked(packets_.empty() ? INT64_MIN
                                    : packets_.back().ptsUs - ringSeconds_ * 1000000);
  return Status::Ok();
}

void AudioPacketRing::EvictBefore(int64_t keepStartUs) {
  std::lock_guard<std::mutex> lock(mu_);
  DropBeforeLocked(keepStartUs);
}

void AudioPacketRing::DropBeforeLocked(int64_t keepStartUs) {
  // Kept: the packet that holds keepStartUs and the one before it, the
  // pre-roll its decode needs (the reads start there too, AudioPacketReader::
  // SeekTo). At the stream's start that is the packet with the encoder priming
  // (AAC: before 0): without it the first real frame decodes without its
  // pre-roll and a reader takes the packet after it for the stream's start.
  while (packets_.size() >= 3 && packets_[2].ptsUs <= keepStartUs) {
    DropFrontLocked();
  }
}

void AudioPacketRing::DropFrontLocked() {
  bytes_ -= static_cast<int64_t>(packets_.front().payload.size());
  packets_.erase(packets_.begin());
  ++firstIndex_;
}

}  // namespace video
}  // namespace sherpa_onnx
