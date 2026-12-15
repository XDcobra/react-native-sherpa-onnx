#include "core/FileIo.h"
#include "decode/FakeDecoder.h"
#include "live/LiveVideoEntry.h"
#include "live/PacketSpool.h"

#include <dirent.h>
#include <fcntl.h>
#include <unistd.h>

#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

std::string TmpDir() {
  char tmpl[] = "/tmp/vbsp_XXXXXX";
  if (mkdtemp(tmpl) == nullptr) {
    return {};
  }
  return tmpl;
}

}  // namespace

TEST(PacketSpool, RoundTrip) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  PacketSpool spool;
  VideoTrackInfo t;
  t.codedWidth = 64;
  t.codedHeight = 48;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::Path;
  opts.directory = dir;
  ASSERT_TRUE(spool.Open(dir, "testuuid", t, opts).ok);
  auto p = FakeDecoderBackend::MakePacket(0, 0, 0, kSampleKey);
  ASSERT_TRUE(spool.Enqueue(p).ok);
  EncodedPacket out;
  ASSERT_TRUE(spool.Read(0, &out).ok);
  EXPECT_EQ(out.ptsUs, 0);
  EXPECT_EQ(out.payload.size(), p.payload.size());
  spool.Finish();
}

class EnospcIo : public PosixFileIo {
 public:
  int64_t Pwrite(int fd, const void* buf, size_t n, int64_t offset) override {
    (void)fd;
    (void)buf;
    (void)n;
    (void)offset;
    errno = ENOSPC;
    return -1;
  }
};

TEST(PacketSpool, InjectedEnospcRingOnly) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  EnospcIo io;
  SetDefaultFileIoForTest(&io);
  PacketSpool spool;
  VideoTrackInfo t;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::Session;
  opts.directory = dir;
  // Open itself uses Pwrite for header → fail or deactivate.
  auto st = spool.Open(dir, "nospc", t, opts);
  SetDefaultFileIoForTest(nullptr);
  if (st.ok) {
    EXPECT_FALSE(spool.active());
  }
}

// ---- retention { mode: 'maxDuration' }: the spool keeps the newest maxMs ----

namespace {

int CountSpoolFiles(const std::string& dir) {
  int n = 0;
  DIR* d = opendir(dir.c_str());
  if (d == nullptr) return -1;
  while (dirent* e = readdir(d)) {
    const std::string name = e->d_name;
    if (name.size() > 5 && name.compare(name.size() - 5, 5, ".vbsp") == 0) ++n;
  }
  closedir(d);
  return n;
}

constexpr int64_t kFrameUs = 33333;

// `seconds` of 30 fps video, a keyframe every second (as the example clip).
std::vector<EncodedPacket> Clip30(int seconds, int64_t firstIndex = 0) {
  std::vector<EncodedPacket> out;
  for (int i = 0; i < seconds * 30; ++i) {
    const int64_t pts = (firstIndex + i) * kFrameUs;
    out.push_back(FakeDecoderBackend::MakePacket(
        firstIndex + i, pts, pts, i % 30 == 0 ? kSampleKey : 0u));
  }
  return out;
}

bool HasEvent(const std::vector<SpoolEvent>& events, const std::string& type) {
  for (const auto& e : events) {
    if (e.type == type) return true;
  }
  return false;
}

}  // namespace

TEST(PacketSpoolRetention, AMaxSecondsSpoolDropsItsOldestSegments) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  PacketSpool spool;
  VideoTrackInfo t;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::MaxSeconds;
  opts.maxSeconds = 2;
  ASSERT_TRUE(spool.Open(dir, "capped", t, opts).ok);
  for (const auto& p : Clip30(8)) ASSERT_TRUE(spool.Enqueue(p).ok);
  // Whole one-second pieces go once the rest still covers 2 s: 5 s..8 s stay.
  EXPECT_EQ(spool.rangeUs().startUs, 150 * kFrameUs);
  EXPECT_EQ(spool.presentationCount(), 90);
  EncodedPacket out;
  EXPECT_EQ(spool.Read(0, &out).errorCode, std::string(kErrFrameEvicted));
  EXPECT_EQ(spool.Read(149, &out).errorCode, std::string(kErrFrameEvicted));
  for (int64_t i = 150; i < 240; ++i) {
    auto st = spool.Read(i, &out);
    ASSERT_TRUE(st.ok) << "index " << i << ": " << st.errorMessage;
    EXPECT_EQ(out.ptsUs, i * kFrameUs);
  }
  EXPECT_EQ(CountSpoolFiles(dir), 3);
  EXPECT_TRUE(HasEvent(spool.TakeEvents(), "spoolOverflow"));
  spool.CloseAndDelete();
  EXPECT_EQ(CountSpoolFiles(dir), 0);
}

TEST(PacketSpoolRetention, AMaxSecondsSpoolDropsTheAudioOfItsOldestSegments) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  PacketSpool spool;
  VideoTrackInfo t;
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.sampleRate = 48000;
  a.channels = 1;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::MaxSeconds;
  opts.maxSeconds = 2;
  ASSERT_TRUE(spool.Open(dir, "cappedaudio", t, opts, &a).ok);
  int64_t audioIndex = 0;
  for (const auto& p : Clip30(8)) {
    ASSERT_TRUE(spool.Enqueue(p).ok);
    EncodedPacket ap;
    ap.ptsUs = ap.dtsUs = p.ptsUs;
    ap.flags = kSampleKey;
    ap.payload.assign(8, static_cast<uint8_t>(audioIndex++));
    ASSERT_TRUE(spool.EnqueueAudio(ap).ok);
  }
  EncodedPacket out;
  EXPECT_FALSE(spool.ReadAudio(0, &out).ok);
  // Audio written with video 150 (5 s) and later stays.
  ASSERT_TRUE(spool.ReadAudio(150, &out).ok);
  EXPECT_EQ(out.ptsUs, 150 * kFrameUs);
  ASSERT_TRUE(spool.ReadAudio(239, &out).ok);
  EXPECT_EQ(out.ptsUs, 239 * kFrameUs);
}

TEST(PacketSpoolRetention, ASessionSpoolStartsASegmentPerSegmentSpan) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  PacketSpool spool;
  VideoTrackInfo t;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::Path;
  opts.directory = dir;
  ASSERT_TRUE(spool.Open(dir, "rotate", t, opts).ok);
  for (const auto& p : Clip30(25)) ASSERT_TRUE(spool.Enqueue(p).ok);
  // 10 s segments: 0–10, 10–20, 20–25 (not one per keyframe after 10 s).
  EXPECT_EQ(CountSpoolFiles(dir), 3);
  EncodedPacket out;
  ASSERT_TRUE(spool.Read(0, &out).ok);
  ASSERT_TRUE(spool.Read(749, &out).ok);
  EXPECT_EQ(out.ptsUs, 749 * kFrameUs);
}

namespace {

std::shared_ptr<LiveVideoEntry> CappedLive(const std::string& dir,
                                           SpoolRetentionMode mode,
                                           double maxSeconds) {
  LiveVideoOptions opts;
  opts.ringUs = 1000000;
  opts.spool.mode = mode;
  opts.spool.maxSeconds = maxSeconds;
  auto e = LiveVideoEntry::Create(opts, dir);
  VideoTrackInfo t;
  t.codedWidth = 64;
  t.codedHeight = 48;
  EXPECT_TRUE(e->SetCodecConfig(VideoCodec::H264, {}, t).ok);
  return e;
}

}  // namespace

TEST(LiveVideoRetention, AMaxSecondsBufferMovesItsSeekableStartAndEvicts) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  auto e = CappedLive(dir, SpoolRetentionMode::MaxSeconds, 2);
  int overflow = 0;
  e->SetEventFn([&](const std::string& type) {
    if (type == "spoolOverflow") ++overflow;
  });
  for (const auto& p : Clip30(8)) ASSERT_TRUE(e->AppendPacket(p).ok);
  const auto info = e->Info();
  EXPECT_TRUE(info.hasActiveSpool);
  EXPECT_EQ(info.seekableRange.startUs, 150 * kFrameUs);
  EXPECT_GT(overflow, 0);
  EncodedPacket out;
  // Decode order = presentation order here (no B-frames).
  EXPECT_EQ(e->ReadPacket(30, &out).errorCode, std::string(kErrFrameEvicted));
  ASSERT_TRUE(e->ReadPacket(150, &out).ok);
  EXPECT_EQ(out.ptsUs, 150 * kFrameUs);
}

TEST(LiveVideoRetention, SpoolOpenFailureEmitsErrorAndKeepsRecording) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  LiveVideoOptions opts;
  opts.spool.mode = SpoolRetentionMode::Path;
  opts.spool.directory = dir + "/not-a-directory";
  auto& io = DefaultFileIo();
  const int fd = io.Open(opts.spool.directory.c_str(), O_CREAT | O_WRONLY, 0600);
  ASSERT_GE(fd, 0);
  io.Close(fd);

  auto entry = LiveVideoEntry::Create(opts, dir);
  int spoolErrors = 0;
  entry->SetEventFn([&](const std::string& type) {
    if (type == "spoolError") ++spoolErrors;
  });
  VideoTrackInfo track;
  track.codedWidth = 64;
  track.codedHeight = 48;
  ASSERT_TRUE(entry->SetCodecConfig(VideoCodec::H264, {}, track).ok);
  EXPECT_EQ(spoolErrors, 1);
  EXPECT_FALSE(entry->Info().hasActiveSpool);
  ASSERT_TRUE(entry->AppendPacket(FakeDecoderBackend::MakePacket(0, 0, 0, kSampleKey)).ok);
  EncodedPacket out;
  EXPECT_TRUE(entry->ReadPacket(0, &out).ok);
  EXPECT_EQ(spoolErrors, 1);
  io.Unlink(opts.spool.directory.c_str());
  rmdir(dir.c_str());
}

TEST(LiveVideoRetention, TheBridgeOptionsCarryTheCapAndRejectABadOne) {
  LiveVideoOptions o;
  // The bridges pass ms (ring and maxDuration cap); the spool keeps seconds.
  ASSERT_TRUE(ParseLiveVideoOptions(4000, 2, 2500, "", &o).ok);
  EXPECT_EQ(o.ringUs, 4000000);
  EXPECT_EQ(o.spool.mode, SpoolRetentionMode::MaxSeconds);
  EXPECT_DOUBLE_EQ(o.spool.maxSeconds, 2.5);
  EXPECT_EQ(ParseLiveVideoOptions(10000, 2, 0, "", &o).errorCode,
            std::string(kErrInvalidArgument));
  EXPECT_EQ(ParseLiveVideoOptions(10000, 2, -1, "", &o).errorCode,
            std::string(kErrInvalidArgument));
  EXPECT_EQ(ParseLiveVideoOptions(10000, 2, std::nan(""), "", &o).errorCode,
            std::string(kErrInvalidArgument));
  EXPECT_EQ(ParseLiveVideoOptions(10000, 3, 0, "", &o).errorCode,
            std::string(kErrInvalidArgument));
  EXPECT_EQ(ParseLiveVideoOptions(10000, 7, 0, "", &o).errorCode,
            std::string(kErrInvalidArgument));
  ASSERT_TRUE(ParseLiveVideoOptions(0, 0, 0, "", &o).ok);
  EXPECT_EQ(o.ringUs, 10000000);
  EXPECT_EQ(o.spool.mode, SpoolRetentionMode::Session);
  ASSERT_TRUE(ParseLiveVideoOptions(10000, 3, 0, "/tmp/x", &o).ok);
  EXPECT_EQ(o.spool.directory, "/tmp/x");
}

TEST(LiveVideoRetention, ASessionBufferKeepsEverything) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  auto e = CappedLive(dir, SpoolRetentionMode::Session, 0);
  for (const auto& p : Clip30(8)) ASSERT_TRUE(e->AppendPacket(p).ok);
  EXPECT_EQ(e->Info().seekableRange.startUs, 0);
  EncodedPacket out;
  ASSERT_TRUE(e->ReadPacket(30, &out).ok);
  EXPECT_EQ(out.ptsUs, 30 * kFrameUs);
}

TEST(LiveVideoRetention, PacketsTheRingDropsBeforeTheFirstKeyAreNotSpooled) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  auto e = CappedLive(dir, SpoolRetentionMode::Session, 0);
  // Three frames before the first keyframe (a stream joined mid-GOP).
  for (int i = 0; i < 3; ++i) {
    auto p = FakeDecoderBackend::MakePacket(i, i * kFrameUs, i * kFrameUs, 0);
    ASSERT_TRUE(e->AppendPacket(p).ok);
  }
  for (const auto& p : Clip30(4, 3)) ASSERT_TRUE(e->AppendPacket(p).ok);
  // Presentation 0 is the first keyframe (pts 3 frames); the ring no longer
  // holds it, so the spool answers with the same packet.
  EncodedPacket out;
  ASSERT_TRUE(e->ReadPacket(0, &out).ok);
  EXPECT_EQ(out.ptsUs, 3 * kFrameUs);
  EXPECT_NE(out.flags & kSampleKey, 0u);
}
