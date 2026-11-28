#include "core/FileIo.h"
#include "decode/FakeDecoder.h"
#include "live/AudioPacketRing.h"
#include "live/LiveVideoEntry.h"
#include "live/PacketSpool.h"

#include <unistd.h>

#include <cstdlib>
#include <string>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

std::string TmpDir() {
  char tmpl[] = "/tmp/vbaudio_XXXXXX";
  if (mkdtemp(tmpl) == nullptr) return {};
  return tmpl;
}

EncodedPacket AudioPkt(int64_t pts, size_t n) {
  EncodedPacket p;
  p.ptsUs = pts;
  p.payload.assign(n, 0xAB);
  return p;
}

}  // namespace

TEST(LiveAudio, RingEvictsWithVideoStart) {
  AudioPacketRing ring;
  ring.Configure(1, 1024 * 1024);
  AudioTimeline tl;
  for (int i = 0; i < 20; ++i) {
    ASSERT_TRUE(ring.Append(AudioPkt(i * 100000, 64), &tl).ok);
  }
  ring.EvictBefore(1'000'000);
  EXPECT_GE(ring.rangeUs().startUs, 1'000'000 - 100000);
}

TEST(LiveAudio, SpoolV2AudioRoundTrip) {
  auto dir = TmpDir();
  ASSERT_FALSE(dir.empty());
  PacketSpool spool;
  VideoTrackInfo t;
  t.codedWidth = 16;
  t.codedHeight = 16;
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.sampleRate = 48000;
  a.channels = 2;
  a.decodable = true;
  SpoolOptions opts;
  opts.mode = SpoolRetentionMode::Path;
  opts.directory = dir;
  ASSERT_TRUE(spool.Open(dir, "auduuid", t, opts, &a).ok);
  auto v = FakeDecoderBackend::MakePacket(0, 0, 0, kSampleKey);
  ASSERT_TRUE(spool.Enqueue(v).ok);
  auto ap = AudioPkt(0, 32);
  ASSERT_TRUE(spool.EnqueueAudio(ap).ok);
  EncodedPacket out;
  ASSERT_TRUE(spool.Read(0, &out).ok);
  EncodedPacket aout;
  ASSERT_TRUE(spool.ReadAudio(0, &aout).ok);
  EXPECT_EQ(aout.payload.size(), 32u);
  EXPECT_EQ(spool.audioCount(), 1);
  EXPECT_TRUE(spool.Recover());
  spool.Finish();
}

TEST(LiveAudio, LiveEntryAudioWriter) {
  LiveVideoOptions opts;
  opts.spool.mode = SpoolRetentionMode::None;
  auto e = LiveVideoEntry::Create(opts, "/tmp");
  ASSERT_NE(e, nullptr);
  VideoTrackInfo t;
  t.codedWidth = 16;
  t.codedHeight = 16;
  ASSERT_TRUE(e->SetCodecConfig(VideoCodec::H264, {}, t).ok);
  AudioTrackInfo a;
  a.codec = AudioCodec::Aac;
  a.sampleRate = 48000;
  a.channels = 2;
  a.decodable = true;
  ASSERT_TRUE(e->SetAudioConfig(a).ok);
  auto v = FakeDecoderBackend::MakePacket(0, 0, 0, kSampleKey);
  ASSERT_TRUE(e->AppendPacket(v).ok);
  ASSERT_TRUE(e->AppendAudioPacket(AudioPkt(0, 16)).ok);
  EncodedPacket out;
  ASSERT_TRUE(e->ReadAudioPacket(0, &out).ok);
  EXPECT_EQ(out.payload.size(), 16u);
  auto info = e->Info();
  ASSERT_TRUE(info.audio.has_value());
  EXPECT_EQ(info.audio->sampleRate, 48000);
}

// The ring keeps, of the audio before the video ring's start, the packet that
// holds that time and the one before it (the decode's pre-roll); at the
// stream's start that is the packet with the AAC priming before 0.
TEST(LiveAudio, RingKeepsThePreRollOfThePacketAtTheVideoStart) {
  AudioPacketRing ring;
  ring.Configure(10'000'000, 1024 * 1024);  // 10 s in µs
  AudioTimeline tl;
  // AAC at 48 kHz: 1024 samples = 21333 us, the first packet is the priming.
  for (int i = 0; i < 10; ++i) {
    ASSERT_TRUE(ring.Append(AudioPkt(-21333 + i * 21333, 64), &tl).ok);
  }
  ring.EvictBefore(0);
  EXPECT_EQ(ring.firstIndex(), 0) << "the priming packet before 0 stays";
  ring.EvictBefore(30000);  // inside packet 2 (21333..42666)
  EXPECT_EQ(ring.firstIndex(), 1);
  ring.EvictBefore(42666);  // packet 3 starts at 42666
  EXPECT_EQ(ring.firstIndex(), 2);
  ring.EvictBefore(1'000'000);  // after the newest: the last two stay
  EXPECT_EQ(ring.firstIndex(), 8);
  EXPECT_EQ(ring.lastIndex(), 9);
}

// A live buffer's audio timeline keeps each packet's length, so its audio ends
// where its newest packet ends, not where that packet starts.
TEST(LiveAudio, TheTimelineKeepsThePacketLength) {
  AudioPacketRing ring;
  ring.Configure(10'000'000, 1024 * 1024);  // 10 s in µs
  AudioTimeline tl;
  for (int i = 0; i < 3; ++i) {
    auto p = AudioPkt(i * 21333, 64);
    p.durationUs = i < 2 ? 21333 : 13333;
    ASSERT_TRUE(ring.Append(p, &tl).ok);
  }
  EXPECT_EQ(tl.endUs(), 2 * 21333 + 13333);
}

// The ring's own time window (ringUs back from the newest packet) keeps
// the pre-roll of its first packet too, so a video ring of the same length
// still has the audio its oldest frame needs.
TEST(LiveAudio, TheRingWindowKeepsThePreRollOfItsStart) {
  AudioPacketRing ring;
  ring.Configure(1'000'000, 1024 * 1024);  // 1 s in µs
  AudioTimeline tl;
  for (int i = 0; i < 100; ++i) {
    ASSERT_TRUE(ring.Append(AudioPkt(i * 21333, 64), &tl).ok);
  }
  // Newest 2111967: the window starts at 1111967, inside packet 52 (1109316).
  EXPECT_EQ(ring.firstIndex(), 51);
  EXPECT_EQ(ring.lastIndex(), 99);
}
