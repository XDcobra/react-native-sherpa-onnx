#include "live/PacketSpool.h"

#include "VideoLog.h"
#include "live/Crc32.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>

namespace sherpa_onnx {
namespace video {
namespace {

constexpr uint32_t kFileMagic = 0x56425350;  // VBSP
constexpr uint32_t kRecMagic = 0x56425243;   // VBRC
constexpr uint32_t kVersion = 2;
constexpr size_t kMaxQueue = 64;

bool WriteU32(FileIo& io, int fd, int64_t* off, uint32_t v) {
  uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                  static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
  const int64_t n = io.Pwrite(fd, b, 4, *off);
  if (n != 4) {
    return false;
  }
  *off += 4;
  return true;
}

bool WriteI64(FileIo& io, int fd, int64_t* off, int64_t v) {
  uint8_t b[8];
  for (int i = 0; i < 8; ++i) {
    b[i] = static_cast<uint8_t>(static_cast<uint64_t>(v) >> (8 * i));
  }
  const int64_t n = io.Pwrite(fd, b, 8, *off);
  if (n != 8) {
    return false;
  }
  *off += 8;
  return true;
}

bool ReadU32(FileIo& io, int fd, int64_t* off, uint32_t* v) {
  uint8_t b[4];
  const int64_t n = io.Pread(fd, b, 4, *off);
  if (n != 4) {
    return false;
  }
  *v = static_cast<uint32_t>(b[0]) | (static_cast<uint32_t>(b[1]) << 8) |
       (static_cast<uint32_t>(b[2]) << 16) | (static_cast<uint32_t>(b[3]) << 24);
  *off += 4;
  return true;
}

bool ReadI64(FileIo& io, int fd, int64_t* off, int64_t* v) {
  uint8_t b[8];
  const int64_t n = io.Pread(fd, b, 8, *off);
  if (n != 8) {
    return false;
  }
  uint64_t u = 0;
  for (int i = 0; i < 8; ++i) {
    u |= static_cast<uint64_t>(b[i]) << (8 * i);
  }
  *v = static_cast<int64_t>(u);
  *off += 8;
  return true;
}

}  // namespace

PacketSpool::~PacketSpool() { CloseAndDelete(); }

bool PacketSpool::active() const {
  std::lock_guard<std::mutex> lock(mu_);
  return active_;
}

TimeRange PacketSpool::rangeUs() const {
  std::lock_guard<std::mutex> lock(mu_);
  return range_;
}

int64_t PacketSpool::presentationCount() const {
  std::lock_guard<std::mutex> lock(mu_);
  return static_cast<int64_t>(offsets_.size());
}

std::vector<SpoolEvent> PacketSpool::TakeEvents() {
  std::lock_guard<std::mutex> lock(mu_);
  auto e = std::move(events_);
  events_.clear();
  return e;
}

Status PacketSpool::WriteHeader(int fd, const VideoTrackInfo& track) {
  auto& io = DefaultFileIo();
  int64_t off = 0;
  if (!WriteU32(io, fd, &off, kFileMagic) || !WriteU32(io, fd, &off, kVersion)) {
    return Status::Fail(kErrSpoolIo, "header magic");
  }
  if (!WriteU32(io, fd, &off, VideoCodecSpoolId(track.codec))) {
    return Status::Fail(kErrSpoolIo, "header codec");
  }
  if (!WriteU32(io, fd, &off, static_cast<uint32_t>(track.codedWidth)) ||
      !WriteU32(io, fd, &off, static_cast<uint32_t>(track.codedHeight))) {
    return Status::Fail(kErrSpoolIo, "header size");
  }
  const uint32_t clen = static_cast<uint32_t>(track.codecConfig.size());
  if (!WriteU32(io, fd, &off, clen)) {
    return Status::Fail(kErrSpoolIo, "header clen");
  }
  if (clen > 0) {
    if (io.Pwrite(fd, track.codecConfig.data(), clen, off) !=
        static_cast<int64_t>(clen)) {
      return Status::Fail(kErrSpoolIo, "header config");
    }
    off += clen;
  }
  const uint32_t hasAudio = audio_ ? 1u : 0u;
  if (!WriteU32(io, fd, &off, hasAudio)) {
    return Status::Fail(kErrSpoolIo, "header audio flag");
  }
  if (audio_) {
    if (!WriteU32(io, fd, &off, static_cast<uint32_t>(audio_->codec)) ||
        !WriteU32(io, fd, &off, static_cast<uint32_t>(audio_->sampleRate)) ||
        !WriteU32(io, fd, &off, static_cast<uint32_t>(audio_->channels))) {
      return Status::Fail(kErrSpoolIo, "header audio");
    }
    const uint32_t elen = static_cast<uint32_t>(audio_->extradata.size());
    if (!WriteU32(io, fd, &off, elen)) {
      return Status::Fail(kErrSpoolIo, "header extra");
    }
    if (elen > 0) {
      if (io.Pwrite(fd, audio_->extradata.data(), elen, off) !=
          static_cast<int64_t>(elen)) {
        return Status::Fail(kErrSpoolIo, "header extra bytes");
      }
    }
  }
  return Status::Ok();
}

Status PacketSpool::Open(const std::string& cacheDir, const std::string& uuid,
                         const VideoTrackInfo& track, const SpoolOptions& opts,
                         const AudioTrackInfo* audio) {
  std::lock_guard<std::mutex> lock(mu_);
  opts_ = opts;
  track_ = track;
  uuid_ = uuid;
  if (audio) audio_ = *audio;
  if (opts.mode == SpoolRetentionMode::None) {
    active_ = false;
    return Status::Ok();
  }
  dir_ = opts.mode == SpoolRetentionMode::Path && !opts.directory.empty()
             ? opts.directory
             : cacheDir;
  if (dir_.empty()) {
    return Status::Fail(kErrSpoolIo, "spool dir");
  }
  std::error_code ec;
  std::filesystem::create_directories(dir_, ec);
  FsSpace space;
  auto st = DefaultFileIo().StatVfs(dir_.c_str(), &space);
  if (st.ok && space.availableBytes > 0 && space.availableBytes < 64 * 1024) {
    events_.push_back({"spoolError", "ENOSPC"});
    active_ = false;
    return Status::Ok();
  }
  Segment seg;
  auto os = OpenSegmentLocked(&seg);
  if (!os.ok) {
    return os;
  }
  segments_.push_back(std::move(seg));
  active_ = true;
  return Status::Ok();
}

Status PacketSpool::OpenSegmentLocked(Segment* seg) {
  char name[128];
  std::snprintf(name, sizeof(name), "vid_live_%s_s%04d.vbsp", uuid_.c_str(),
                nextSegmentNo_);
  seg->path = dir_ + "/" + name;
  seg->fd = DefaultFileIo().Open(seg->path.c_str(), O_RDWR | O_CREAT | O_TRUNC,
                                 0600);
  if (seg->fd < 0) {
    return Status::Fail(kErrSpoolIo, "open segment");
  }
  auto hs = WriteHeader(seg->fd, track_);
  if (!hs.ok) {
    DefaultFileIo().Close(seg->fd);
    seg->fd = -1;
    DefaultFileIo().Unlink(seg->path.c_str());
    return hs;
  }
  struct stat sb {};
  if (::fstat(seg->fd, &sb) == 0) {
    seg->bytes = sb.st_size;
  }
  seg->startPres = nextPres_;
  ++nextSegmentNo_;
  return Status::Ok();
}

int64_t PacketSpool::SegmentSpanUsLocked() const {
  int64_t span = opts_.segmentSeconds > 0 ? opts_.segmentSeconds * 1000000 : 0;
  if (opts_.mode == SpoolRetentionMode::MaxSeconds && opts_.maxSeconds > 0) {
    const int64_t quarter =
        std::max<int64_t>(1, std::llround(opts_.maxSeconds * 1e6 / 4));
    span = span > 0 ? std::min(span, quarter) : quarter;
  }
  return span;
}

PacketSpool::Segment& PacketSpool::SegmentOfLocked(int absoluteNo) {
  return segments_[static_cast<size_t>(absoluteNo - firstSegmentNo_)];
}

void PacketSpool::EvictLocked() {
  if (opts_.mode != SpoolRetentionMode::MaxSeconds || opts_.maxSeconds <= 0) {
    return;
  }
  const int64_t keepUs = std::llround(opts_.maxSeconds * 1e6);
  bool evicted = false;
  // The oldest segment goes once the ones after it still cover the cap.
  while (segments_.size() > 1 && segments_[1].count > 0 &&
         range_.endUs - segments_[1].startUs >= keepUs) {
    Segment& old = segments_.front();
    if (old.fd >= 0) {
      DefaultFileIo().Close(old.fd);
    }
    DefaultFileIo().Unlink(old.path.c_str());
    const auto nv = static_cast<std::ptrdiff_t>(
        std::min<int64_t>(old.count, static_cast<int64_t>(offsets_.size())));
    offsets_.erase(offsets_.begin(), offsets_.begin() + nv);
    segmentOf_.erase(segmentOf_.begin(), segmentOf_.begin() + nv);
    firstPres_ += nv;
    const auto na = static_cast<std::ptrdiff_t>(std::min<int64_t>(
        old.audioCount, static_cast<int64_t>(audioOffsets_.size())));
    audioOffsets_.erase(audioOffsets_.begin(), audioOffsets_.begin() + na);
    audioSegmentOf_.erase(audioSegmentOf_.begin(),
                          audioSegmentOf_.begin() + na);
    firstAudio_ += na;
    segments_.erase(segments_.begin());
    ++firstSegmentNo_;
    range_.startUs = segments_.front().startUs;
    evicted = true;
  }
  if (evicted) {
    events_.push_back({"spoolOverflow", "maxDuration"});
  }
}

Status PacketSpool::WriteRecord(int fd, const EncodedPacket& pkt, int64_t* offset) {
  auto& io = DefaultFileIo();
  int64_t off = *offset;
  const uint32_t crc = Crc32(pkt.payload.data(), pkt.payload.size());
  if (!WriteU32(io, fd, &off, kRecMagic) ||
      !WriteU32(io, fd, &off, static_cast<uint32_t>(pkt.payload.size())) ||
      !WriteI64(io, fd, &off, pkt.ptsUs) || !WriteI64(io, fd, &off, pkt.dtsUs) ||
      !WriteU32(io, fd, &off, pkt.flags) || !WriteU32(io, fd, &off, crc)) {
    return Status::Fail(kErrSpoolIo, "record header");
  }
  if (!pkt.payload.empty()) {
    const int64_t n =
        io.Pwrite(fd, pkt.payload.data(), pkt.payload.size(), off);
    if (n != static_cast<int64_t>(pkt.payload.size())) {
      errno = ENOSPC;
      return Status::Fail(kErrSpoolIo, "ENOSPC");
    }
    off += n;
  }
  *offset = off;
  return Status::Ok();
}

Status PacketSpool::Enqueue(const EncodedPacket& pkt) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!active_) {
    return Status::Ok();
  }
  if (overflow_) {
    if ((pkt.flags & kSampleKey) == 0) {
      return Status::Ok();
    }
    overflow_ = false;
    EncodedPacket d = pkt;
    d.flags |= kSampleDiscontinuity;
    // fall through and write
    EncodedPacket toWrite = d;
    if (segments_.empty()) {
      return Status::Fail(kErrSpoolIo, "no segment");
    }
    auto& seg = segments_.back();
    int64_t off = seg.bytes;
    auto st = WriteRecord(seg.fd, toWrite, &off);
    if (!st.ok) {
      events_.push_back({"spoolError", st.errorMessage});
      active_ = false;
      return Status::Ok();
    }
    if (seg.count == 0) {
      seg.startUs = toWrite.ptsUs;
    }
    offsets_.push_back(seg.bytes);
    segmentOf_.push_back(firstSegmentNo_ +
                         static_cast<int>(segments_.size() - 1));
    seg.bytes = off;
    seg.count++;
    ++nextPres_;
    if (range_.endUs == 0 && range_.startUs == 0) {
      range_.startUs = toWrite.ptsUs;
      range_.endUs = toWrite.ptsUs;
    }
    range_.endUs = std::max(range_.endUs, toWrite.ptsUs);
    EvictLocked();
    return Status::Ok();
  }
  if (queue_.size() >= kMaxQueue) {
    overflow_ = true;
    events_.push_back({"spoolOverflow", "queue"});
    VIDEO_LOGW("video.spool overflow");
    return Status::Ok();
  }
  if (segments_.empty()) {
    return Status::Fail(kErrSpoolIo, "no segment");
  }
  auto& seg = segments_.back();
  const bool key = (pkt.flags & kSampleKey) != 0;
  const int64_t spanUs = SegmentSpanUsLocked();
  // A segment starts on a keyframe once the current one is long (or big)
  // enough: its own span, not the whole spool's.
  if (key && seg.count > 0 &&
      (seg.bytes >= opts_.segmentMaxBytes ||
       (spanUs > 0 && pkt.ptsUs - seg.startUs >= spanUs))) {
    Segment nseg;
    if (!OpenSegmentLocked(&nseg).ok) {
      events_.push_back({"spoolError", "rotate"});
      active_ = false;
      return Status::Ok();
    }
    segments_.push_back(std::move(nseg));
  }
  auto& cur = segments_.back();
  int64_t off = cur.bytes;
  auto st = WriteRecord(cur.fd, pkt, &off);
  if (!st.ok) {
    events_.push_back({"spoolError", st.errorMessage});
    active_ = false;
    VIDEO_LOGE("video.spool write failed; ring-only");
    return Status::Ok();
  }
  if (cur.count == 0) {
    cur.startUs = pkt.ptsUs;
  }
  offsets_.push_back(cur.bytes);
  segmentOf_.push_back(firstSegmentNo_ + static_cast<int>(segments_.size() - 1));
  cur.bytes = off;
  cur.count++;
  // The latest frame, not the last packet (with B-frames an earlier frame).
  if (nextPres_ == 0) {
    range_.startUs = pkt.ptsUs;
    range_.endUs = pkt.ptsUs;
  }
  range_.endUs = std::max(range_.endUs, pkt.ptsUs);
  ++nextPres_;
  EvictLocked();
  return Status::Ok();
}

Status PacketSpool::Read(int64_t decodeIndex, EncodedPacket* out) {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t rel = decodeIndex - firstPres_;
  if (out == nullptr || rel < 0 ||
      static_cast<size_t>(rel) >= offsets_.size()) {
    return Status::Fail(kErrFrameEvicted, "spool index");
  }
  const int si = segmentOf_[static_cast<size_t>(rel)];
  const int64_t off0 = offsets_[static_cast<size_t>(rel)];
  auto& io = DefaultFileIo();
  int fd = SegmentOfLocked(si).fd;
  int64_t off = off0;
  uint32_t magic = 0, len = 0, flags = 0, crc = 0;
  int64_t pts = 0, dts = 0;
  if (!ReadU32(io, fd, &off, &magic) || magic != kRecMagic ||
      !ReadU32(io, fd, &off, &len) || !ReadI64(io, fd, &off, &pts) ||
      !ReadI64(io, fd, &off, &dts) || !ReadU32(io, fd, &off, &flags) ||
      !ReadU32(io, fd, &off, &crc)) {
    return Status::Fail(kErrFileCorrupt, "spool record");
  }
  EncodedPacket pkt;
  pkt.ptsUs = pts;
  pkt.dtsUs = dts;
  pkt.flags = flags;
  pkt.payload.resize(len);
  if (len > 0) {
    if (io.Pread(fd, pkt.payload.data(), len, off) != static_cast<int64_t>(len)) {
      return Status::Fail(kErrFileCorrupt, "spool payload");
    }
    if (Crc32(pkt.payload.data(), pkt.payload.size()) != crc) {
      return Status::Fail(kErrFileCorrupt, "spool crc");
    }
  }
  *out = std::move(pkt);
  return Status::Ok();
}

int64_t PacketSpool::audioCount() const {
  std::lock_guard<std::mutex> lock(mu_);
  return static_cast<int64_t>(audioOffsets_.size());
}

int64_t PacketSpool::firstAudioIndex() const {
  std::lock_guard<std::mutex> lock(mu_);
  return firstAudio_;
}

Status PacketSpool::EnqueueAudio(const EncodedPacket& pkt) {
  std::lock_guard<std::mutex> lock(mu_);
  if (!active_ || segments_.empty()) return Status::Ok();
  auto& cur = segments_.back();
  int64_t off = cur.bytes;
  auto st = WriteRecord(cur.fd, pkt, &off);
  if (!st.ok) return st;
  audioOffsets_.push_back(cur.bytes);
  audioSegmentOf_.push_back(firstSegmentNo_ +
                            static_cast<int>(segments_.size() - 1));
  cur.bytes = off;
  cur.audioCount++;
  return Status::Ok();
}

Status PacketSpool::ReadAudio(int64_t index, EncodedPacket* out) {
  std::lock_guard<std::mutex> lock(mu_);
  const int64_t rel = index - firstAudio_;
  if (out == nullptr || rel < 0 ||
      static_cast<size_t>(rel) >= audioOffsets_.size()) {
    return Status::Fail(kErrFrameEvicted, "audio spool index");
  }
  const int si = audioSegmentOf_[static_cast<size_t>(rel)];
  const int64_t off0 = audioOffsets_[static_cast<size_t>(rel)];
  auto& io = DefaultFileIo();
  int fd = SegmentOfLocked(si).fd;
  int64_t off = off0;
  uint32_t magic = 0, len = 0, flags = 0, crc = 0;
  int64_t pts = 0, dts = 0;
  if (!ReadU32(io, fd, &off, &magic) || magic != kRecMagic ||
      !ReadU32(io, fd, &off, &len) || !ReadI64(io, fd, &off, &pts) ||
      !ReadI64(io, fd, &off, &dts) || !ReadU32(io, fd, &off, &flags) ||
      !ReadU32(io, fd, &off, &crc)) {
    return Status::Fail(kErrFileCorrupt, "audio spool record");
  }
  EncodedPacket pkt;
  pkt.ptsUs = pts;
  pkt.dtsUs = dts;
  pkt.flags = flags;
  pkt.payload.resize(len);
  if (len > 0) {
    if (io.Pread(fd, pkt.payload.data(), len, off) != static_cast<int64_t>(len)) {
      return Status::Fail(kErrFileCorrupt, "audio spool payload");
    }
  }
  *out = std::move(pkt);
  return Status::Ok();
}

Status PacketSpool::Finish() {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& s : segments_) {
    if (s.fd >= 0) {
      DefaultFileIo().Fsync(s.fd);
    }
  }
  return Status::Ok();
}

void PacketSpool::CloseAndDelete() {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto& s : segments_) {
    if (s.fd >= 0) {
      DefaultFileIo().Close(s.fd);
      s.fd = -1;
    }
    // Only a `path` spool (a directory the caller chose) stays on disk.
    if (opts_.mode != SpoolRetentionMode::Path) {
      DefaultFileIo().Unlink(s.path.c_str());
    }
  }
  segments_.clear();
  offsets_.clear();
  segmentOf_.clear();
  audioOffsets_.clear();
  audioSegmentOf_.clear();
  firstSegmentNo_ = nextSegmentNo_;
  active_ = false;
}

bool PacketSpool::Recover() {
  std::lock_guard<std::mutex> lock(mu_);
  if (segments_.empty()) {
    return false;
  }
  auto& io = DefaultFileIo();
  auto& seg = segments_.back();
  int64_t off = 0;
  uint32_t magic = 0, ver = 0;
  if (!ReadU32(io, seg.fd, &off, &magic) || magic != kFileMagic ||
      !ReadU32(io, seg.fd, &off, &ver)) {
    return false;
  }
  uint32_t codec = 0, w = 0, h = 0, clen = 0;
  ReadU32(io, seg.fd, &off, &codec);
  ReadU32(io, seg.fd, &off, &w);
  ReadU32(io, seg.fd, &off, &h);
  ReadU32(io, seg.fd, &off, &clen);
  off += clen;
  if (ver >= 2) {
    uint32_t hasAudio = 0;
    ReadU32(io, seg.fd, &off, &hasAudio);
    if (hasAudio) {
      uint32_t ac = 0, sr = 0, ch = 0, elen = 0;
      ReadU32(io, seg.fd, &off, &ac);
      ReadU32(io, seg.fd, &off, &sr);
      ReadU32(io, seg.fd, &off, &ch);
      ReadU32(io, seg.fd, &off, &elen);
      off += elen;
    }
  }
  int64_t lastGood = off;
  int64_t lastGop = off;
  while (true) {
    int64_t rec = off;
    uint32_t rm = 0, len = 0, flags = 0, crc = 0;
    int64_t pts = 0, dts = 0;
    if (!ReadU32(io, seg.fd, &off, &rm) || rm != kRecMagic ||
        !ReadU32(io, seg.fd, &off, &len) || !ReadI64(io, seg.fd, &off, &pts) ||
        !ReadI64(io, seg.fd, &off, &dts) || !ReadU32(io, seg.fd, &off, &flags) ||
        !ReadU32(io, seg.fd, &off, &crc)) {
      break;
    }
    std::vector<uint8_t> payload(len);
    if (len > 0) {
      if (io.Pread(seg.fd, payload.data(), len, off) != static_cast<int64_t>(len)) {
        break;
      }
      if (Crc32(payload.data(), payload.size()) != crc) {
        break;
      }
      off += len;
    }
    lastGood = off;
    if (flags & kSampleKey) {
      lastGop = rec;
    }
    (void)lastGop;
  }
  DefaultFileIo().Ftruncate(seg.fd, lastGood);
  seg.bytes = lastGood;
  VIDEO_LOGI("video.spool recover truncated to %lld",
             static_cast<long long>(lastGood));
  return true;
}

}  // namespace video
}  // namespace sherpa_onnx
