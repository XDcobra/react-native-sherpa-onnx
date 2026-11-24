#include "VideoTypes.h"
#include "demux/FfmpegProbe.h"

#include <cstdio>
#include <fstream>
#include <string>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

std::string Fixture(const char* name) {
  return std::string("test/fixtures/videobuffer/") + name;
}

bool ContainsIgnoreCase(const std::string& hay, const char* needle) {
  return hay.find(needle) != std::string::npos;
}

}  // namespace

TEST(FfmpegProbe, FfmpegDisabledOrOpens) {
#ifndef HAVE_FFMPEG
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("h264_gop15_b.mp4"), &p);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrFfmpegDisabled);
#else
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("h264_gop15_b.mp4"), &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_TRUE(ContainsIgnoreCase(p.inputFormatName, "mov") ||
              ContainsIgnoreCase(p.inputFormatName, "mp4"))
      << p.inputFormatName;
  EXPECT_NE(p.codecName.find("h264"), std::string::npos) << p.codecName;
  EXPECT_GT(p.codedWidth, 0);
  EXPECT_GT(p.codedHeight, 0);
  EXPECT_GT(p.durationUs, 0);
#endif
}

#ifdef HAVE_FFMPEG

TEST(FfmpegProbe, HevcMov) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("hevc_hvc1.mov"), &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(p.codecName.find("hevc"), std::string::npos) << p.codecName;
  EXPECT_TRUE(ContainsIgnoreCase(p.inputFormatName, "mov") ||
              ContainsIgnoreCase(p.inputFormatName, "mp4"))
      << p.inputFormatName;
}

TEST(FfmpegProbe, H264Mkv) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("h264.mkv"), &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(p.inputFormatName.find("matroska"), std::string::npos)
      << p.inputFormatName;
  EXPECT_NE(p.codecName.find("h264"), std::string::npos) << p.codecName;
}

TEST(FfmpegProbe, VideoPlusAudioSample) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(
      "example/android/app/src/main/assets/test_videos/sample.mp4", &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(p.codecName.find("h264"), std::string::npos) << p.codecName;
  ASSERT_TRUE(p.audioCodecName.has_value());
  EXPECT_NE(p.audioCodecName->find("aac"), std::string::npos)
      << *p.audioCodecName;
}

TEST(FfmpegProbe, Vp9ReportsCodecWithoutOpen) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("vp9.webm"), &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(p.codecName.find("vp9"), std::string::npos) << p.codecName;
  EXPECT_TRUE(ContainsIgnoreCase(p.inputFormatName, "matroska") ||
              ContainsIgnoreCase(p.inputFormatName, "webm"))
      << p.inputFormatName;
}

TEST(FfmpegProbe, AudioOnlyNoVideoTrack) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("audio_only.m4a"), &p);
  ASSERT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrNoVideoTrack);
}

TEST(FfmpegProbe, GarbageRejected) {
  VideoFileProbe p;
  auto st = ProbeVideoFile(Fixture("garbage.bin"), &p);
  ASSERT_FALSE(st.ok);
  EXPECT_FALSE(st.errorCode.empty());
}

TEST(FfmpegProbe, MislabeledMkvAsMp4SniffsMatroska) {
  const std::string src = Fixture("h264.mkv");
  const std::string dst = "/tmp/vb_probe_mislabeled.mp4";
  {
    std::ifstream in(src, std::ios::binary);
    ASSERT_TRUE(in) << src;
    std::ofstream out(dst, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out) << dst;
    out << in.rdbuf();
  }
  VideoFileProbe p;
  auto st = ProbeVideoFile(dst, &p);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  EXPECT_NE(p.inputFormatName.find("matroska"), std::string::npos)
      << p.inputFormatName;
  EXPECT_EQ(p.inputFormatName.find("mp4"), std::string::npos) << p.inputFormatName;
  std::remove(dst.c_str());
}

#endif

#ifdef HAVE_FFMPEG
// E23: `probeVideo` reads the upright size, the rotation and the declared
// colour from the same facts the demuxer's track has, for every rotation.
#include "OfflineVideoEntry.h"
#include "VideoPacketReader.h"
#include "VideoRegistry.h"

TEST(FfmpegProbe, DisplaySizeRotationAndColourAreTheOpenedTracks) {
  const char* const clips[] = {"h264_rot0_wide.mp4",  "h264_rot90_wide.mp4", "h264_rot180_wide.mp4",
                               "h264_rot270_wide.mp4", "h264_rot90.mp4",      "colour_bt601.mp4",
                               "colour_bt709.mp4",     "colour_untagged.mp4", "gpu_colour_bt2020.mp4",
                               "range_full.mp4",       "hevc_main10.mp4"};
  for (const char* clip : clips) {
    SCOPED_TRACE(clip);
    VideoFileProbe p;
    auto st = ProbeVideoFile(Fixture(clip), &p);
    ASSERT_TRUE(st.ok) << st.errorMessage;
    auto opened = VideoRegistry::Instance().CreateOfflineFromFile(Fixture(clip));
    ASSERT_TRUE(opened.ok()) << opened.status.errorMessage;
    const VideoTrackInfo& t = opened.value->packets()->track();
    EXPECT_EQ(p.rotation, t.transform.rotationDegrees);
    EXPECT_EQ(p.displayWidth, t.displayWidth);
    EXPECT_EQ(p.displayHeight, t.displayHeight);
    EXPECT_EQ(p.codedWidth, t.codedWidth);
    // The range can differ (the opened track settles an untagged range later); the rest is the same.
    EXPECT_TRUE(p.color.primaries == t.color.primaries && p.color.transfer == t.color.transfer &&
                p.color.matrix == t.color.matrix)
        << p.color.primaries << "/" << p.color.transfer << "/"
                                    << p.color.matrix << "/" << p.color.range << " vs "
                                    << t.color.primaries << "/" << t.color.transfer << "/"
                                    << t.color.matrix << "/" << t.color.range;
    const bool quarter = p.rotation == 90 || p.rotation == 270;
    EXPECT_EQ(p.displayWidth, quarter ? p.codedHeight : p.codedWidth);
    EXPECT_EQ(p.displayHeight, quarter ? p.codedWidth : p.codedHeight);
    VideoRegistry::Instance().Release(opened.value->id());
  }
  // The rotated fixtures are 32x16 coded: upright 16x32 for the quarter turns.
  VideoFileProbe p90;
  ASSERT_TRUE(ProbeVideoFile(Fixture("h264_rot90_wide.mp4"), &p90).ok);
  EXPECT_EQ(p90.displayWidth, 16);
  EXPECT_EQ(p90.displayHeight, 32);
  VideoFileProbe p180;
  ASSERT_TRUE(ProbeVideoFile(Fixture("h264_rot180_wide.mp4"), &p180).ok);
  EXPECT_EQ(p180.rotation, 180);
  EXPECT_EQ(p180.displayWidth, 32);
  VideoFileProbe p0;
  ASSERT_TRUE(ProbeVideoFile(Fixture("h264_rot0_wide.mp4"), &p0).ok);
  EXPECT_EQ(p0.rotation, 0);
  // A tagged file declares its colour.
  VideoFileProbe c709;
  ASSERT_TRUE(ProbeVideoFile(Fixture("colour_bt709.mp4"), &c709).ok);
  EXPECT_EQ(c709.color.primaries, 1);
  EXPECT_EQ(c709.color.matrix, 1);
}
#endif
