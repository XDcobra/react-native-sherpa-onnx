// G3: the bundled colour-probe clips are what the probe assumes. Each clip
// decodes (FFmpeg, through the SDK's own decoder and its Configure / Submit
// path, as a platform decoder gets it) to one frame whose patches hold the
// stored codes, and the clip lookup picks the clip a stream needs.

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>
#include <string>

#include <gtest/gtest.h>

#include "compose/ColorMath.h"
#include "compose/probe/ProbeClips.h"
#include "decode/FfmpegVideoDecoder.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace {

bool DecodeOne(const VideoTrackInfo& track, const uint8_t* data, size_t size, DecodedRawFrame* out) {
  FfmpegVideoDecoder dec;
  if (!dec.Configure(track).ok) return false;
  EncodedPacket p;
  p.ptsUs = 0;
  p.flags = kSampleKey;
  p.payload.assign(data, data + size);
  if (!dec.Submit(p).ok) return false;
  dec.SignalEnd();
  return dec.Receive(out);
}

// FFmpeg narrows 10-bit to 8-bit NV12 for the CPU path (libyuv's I010ToNV12
// scales by 255 / 1023, not a shift): 10-bit codes are compared after the
// narrowing within one code, 8-bit codes within the patch-mean rounding.
TEST(ComposeProbeClips, PatchesHoldTheStoredCodes) {
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  ASSERT_GT(count, 20);
  std::set<std::string> names;
  for (int i = 0; i < count; ++i) {
    const ProbeClip& c = clips[i];
    EXPECT_TRUE(names.insert(c.name).second) << "duplicate " << c.name;
    DecodedRawFrame f;
    ASSERT_TRUE(DecodeOne(ProbeTrack(c), c.sample, c.sampleSize, &f)) << c.name;
    ASSERT_EQ(f.view.width, c.width) << c.name;
    ASSERT_EQ(f.view.height, c.height) << c.name;
    const double scale = c.bitDepth > 8 ? 4.0 : 1.0;
    const double tol = c.bitDepth > 8 ? 1.0 : 0.6;
    int fit = 0;
    for (int k = 0; k < c.patchCount; ++k) {
      const ProbePatch& p = c.patches[k];
      fit += p.fit ? 1 : 0;
      double y = 0, u = 0, v = 0;
      int n = 0;
      for (int yy = p.y + 4; yy < p.y + p.height - 4; ++yy) {
        for (int xx = p.x + 4; xx < p.x + p.width - 4; ++xx) {
          y += f.view.y.data[static_cast<size_t>(yy) * f.view.y.stride + xx];
          const uint8_t* uv = f.view.uv.data + static_cast<size_t>(yy / 2) * f.view.uv.stride + (xx / 2) * 2;
          u += uv[0];
          v += uv[1];
          ++n;
        }
      }
      EXPECT_NEAR(y / n, p.code[0] / scale, tol) << c.name << " patch " << k;
      EXPECT_NEAR(u / n, p.code[1] / scale, tol) << c.name << " patch " << k;
      EXPECT_NEAR(v / n, p.code[2] / scale, tol) << c.name << " patch " << k;
    }
    EXPECT_EQ(fit, 9) << c.name;
  }
}

TEST(ComposeProbeClips, DetailClipsDecodeToTheirCodes) {
  int count = 0;
  const ProbeDetailClip* clips = ProbeDetailClips(&count);
  ASSERT_GE(count, 1);
  for (int i = 0; i < count; ++i) {
    const ProbeDetailClip& c = clips[i];
    ProbeClip as{};
    as.codec = c.codec;
    as.width = c.width;
    as.height = c.height;
    as.bitDepth = c.bitDepth;
    as.config = c.config;
    as.configSize = c.configSize;
    FfmpegVideoDecoder dec;
    ASSERT_TRUE(dec.Configure(ProbeTrack(as)).ok) << c.name;
    for (int k = 0; k < c.packetCount; ++k) {
      EncodedPacket p;
      p.ptsUs = c.packets[k].ptsUs;
      p.flags = c.packets[k].key ? kSampleKey : 0;
      p.payload.assign(c.packets[k].data, c.packets[k].data + c.packets[k].size);
      ASSERT_TRUE(dec.Submit(p).ok) << c.name << " packet " << k;
    }
    dec.SignalEnd();
    // Output order is the decoder's; match frames by pts order.
    std::vector<DecodedRawFrame> frames;
    DecodedRawFrame f;
    while (dec.Receive(&f)) {
      frames.push_back(std::move(f));
      f = DecodedRawFrame();
    }
    ASSERT_EQ(static_cast<int>(frames.size()), c.frameCount) << c.name;
    std::sort(frames.begin(), frames.end(),
              [](const DecodedRawFrame& a, const DecodedRawFrame& b) { return a.ptsUs < b.ptsUs; });
    const size_t frameCodes =
        static_cast<size_t>(c.width) * c.height + 2 * static_cast<size_t>(c.width / 2) * (c.height / 2);
    for (int k = 0; k < c.frameCount; ++k) {
      const uint16_t* y = c.codes + frameCodes * static_cast<size_t>(k);
      double worst = 0;
      for (int yy = 0; yy < c.height; ++yy) {
        for (int xx = 0; xx < c.width; ++xx) {
          const double want = y[static_cast<size_t>(yy) * c.width + xx] / 4.0;
          const double got = frames[static_cast<size_t>(k)].view.y.data[static_cast<size_t>(yy) * frames[static_cast<size_t>(k)].view.y.stride + xx];
          worst = std::max(worst, std::fabs(got - want));
        }
      }
      EXPECT_LE(worst, 1.0) << c.name << " frame " << k;
    }
  }
}

// The FFmpeg decoder's GPU-input mode keeps 10 bits (P010, MSB-aligned) for
// the plane upload; its default (CPU) mode narrows to 8 bits as before.
TEST(ComposeProbeClips, FfmpegKeepsTenBitsForTheGpuInput) {
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  int checked = 0;
  for (int i = 0; i < count; ++i) {
    const ProbeClip& c = clips[i];
    if (c.bitDepth != 10) continue;
    FfmpegVideoDecoder dec;
    dec.SetKeepHighBitDepth(true);
    ASSERT_TRUE(dec.Configure(ProbeTrack(c)).ok) << c.name;
    EncodedPacket p;
    p.flags = kSampleKey;
    p.payload.assign(c.sample, c.sample + c.sampleSize);
    ASSERT_TRUE(dec.Submit(p).ok);
    dec.SignalEnd();
    DecodedRawFrame f;
    ASSERT_TRUE(dec.Receive(&f)) << c.name;
    EXPECT_EQ(f.bitDepth, 10) << c.name;
    for (int k = 0; k < c.patchCount; ++k) {
      const ProbePatch& patch = c.patches[k];
      const int x = patch.x + patch.width / 2, y = patch.y + patch.height / 2;
      uint16_t ys, us, vs;
      std::memcpy(&ys, f.view.y.data + static_cast<size_t>(y) * f.view.y.stride + x * 2, 2);
      const uint8_t* uv = f.view.uv.data + static_cast<size_t>(y / 2) * f.view.uv.stride + (x / 2) * 4;
      std::memcpy(&us, uv, 2);
      std::memcpy(&vs, uv + 2, 2);
      EXPECT_EQ(ys & 63, 0) << "MSB-aligned";
      EXPECT_NEAR(ys >> 6, patch.code[0], 0.6) << c.name << " patch " << k;
      EXPECT_NEAR(us >> 6, patch.code[1], 0.6) << c.name << " patch " << k;
      EXPECT_NEAR(vs >> 6, patch.code[2], 0.6) << c.name << " patch " << k;
    }
    ++checked;
    // The default mode still narrows.
    FfmpegVideoDecoder cpu;
    ASSERT_TRUE(cpu.Configure(ProbeTrack(c)).ok);
    ASSERT_TRUE(cpu.Submit(p).ok);
    cpu.SignalEnd();
    DecodedRawFrame g;
    ASSERT_TRUE(cpu.Receive(&g));
    EXPECT_EQ(g.bitDepth, 8);
  }
  EXPECT_GE(checked, 3);
}

TEST(ComposeProbeClips, LookupPicksTheStreamsClip) {
  ColorDescription bt709;
  bt709.primaries = 1;
  bt709.transfer = 1;
  bt709.matrix = 1;
  bt709.range = 1;
  const ProbeClip* c = FindProbeClip(VideoCodec::H264, 8, bt709, 1080);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "h264-8-bt709-limited-128");
  ColorDescription full601 = bt709;
  full601.matrix = 5;  // BT.470BG is BT.601
  full601.range = 2;
  c = FindProbeClip(VideoCodec::Hevc, 8, full601, 480);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "hevc-8-bt601-full-128");
  // Untagged: by size class, as the SDK reads such streams.
  ColorDescription none;
  c = FindProbeClip(VideoCodec::H264, 8, none, 480);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "h264-8-untagged-limited-128");
  c = FindProbeClip(VideoCodec::H264, 8, none, 1080);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "h264-8-untagged-limited-720");
  // 10-bit: HLG and SDR BT.2020 are different clips; no 10-bit H.264 clip.
  ColorDescription hlg;
  hlg.primaries = 9;
  hlg.transfer = 18;
  hlg.matrix = 9;
  hlg.range = 1;
  c = FindProbeClip(VideoCodec::Hevc, 10, hlg, 1080);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "hevc-10-bt2020-hlg-limited-128");
  hlg.transfer = 14;
  c = FindProbeClip(VideoCodec::Hevc, 10, hlg, 1080);
  ASSERT_NE(c, nullptr);
  EXPECT_STREQ(c->name, "hevc-10-bt2020-limited-128");
  EXPECT_EQ(FindProbeClip(VideoCodec::H264, 10, hlg, 1080), nullptr);
  // No clip stands for PQ, nor for an untagged matrix with a full-range flag.
  ColorDescription pq = hlg;
  pq.transfer = 16;
  EXPECT_EQ(FindProbeClip(VideoCodec::Hevc, 10, pq, 1080), nullptr);
  ColorDescription untaggedFull;
  untaggedFull.range = 2;
  EXPECT_EQ(FindProbeClip(VideoCodec::H264, 8, untaggedFull, 480), nullptr);
  // Every clip reads like the streams it is found for (matrix, range, depth).
  int count = 0;
  const ProbeClip* clips = ProbeClips(&count);
  for (int i = 0; i < count; ++i) {
    const ProbeClip& clip = clips[i];
    const ProbeClip* found = FindProbeClip(clip.codec, clip.bitDepth, clip.tags, clip.height);
    ASSERT_NE(found, nullptr) << clip.name;
    EXPECT_STREQ(found->name, clip.name);
  }
  EXPECT_NE(FindProbeDetailClip(VideoCodec::Hevc, 10), nullptr);
  EXPECT_EQ(FindProbeDetailClip(VideoCodec::H264, 8), nullptr);
}

}  // namespace
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
