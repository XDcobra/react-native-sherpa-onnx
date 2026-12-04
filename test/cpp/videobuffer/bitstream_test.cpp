#include "demux/BitstreamUtil.h"

#include <vector>

#include <gtest/gtest.h>

using sherpa_onnx::video::BitstreamUtil;
using sherpa_onnx::video::NalInfo;

TEST(BitstreamUtil, AvccAnnexBRoundTrip) {
  std::vector<uint8_t> avcc = {
      0x00, 0x00, 0x00, 0x05, 0x65, 0x88, 0x84, 0x00, 0x01,
      0x00, 0x00, 0x00, 0x03, 0x01, 0x9a, 0x02,
  };
  std::vector<uint8_t> annex;
  ASSERT_TRUE(BitstreamUtil::AvccToAnnexB(avcc.data(), avcc.size(), &annex).ok);
  ASSERT_TRUE(BitstreamUtil::LooksAnnexB(annex.data(), annex.size()));
  std::vector<uint8_t> back;
  ASSERT_TRUE(BitstreamUtil::AnnexBToAvcc(annex.data(), annex.size(), &back).ok);
  EXPECT_EQ(avcc, back);
}

TEST(BitstreamUtil, H264IdrIsKeyAndNonRef) {
  // AVCC: IDR nal type 5 with nal_ref_idc=3; then non-ref slice type 1 ref=0
  std::vector<uint8_t> idr = {0x00, 0x00, 0x00, 0x01, 0x65};
  NalInfo info = BitstreamUtil::InspectH264AccessUnit(idr.data(), idr.size(), true);
  EXPECT_TRUE(info.isKey);
  EXPECT_FALSE(info.isNonRef);

  std::vector<uint8_t> nref = {0x00, 0x00, 0x00, 0x01, 0x01};  // nal_ref_idc=0 type=1
  info = BitstreamUtil::InspectH264AccessUnit(nref.data(), nref.size(), true);
  EXPECT_FALSE(info.isKey);
  EXPECT_TRUE(info.isNonRef);
}

TEST(BitstreamUtil, AvcCSpsPps) {
  std::vector<uint8_t> avcc = {
      0x01, 0x64, 0x00, 0x1e, 0xff, 0xe1, 0x00, 0x03, 0x67, 0x42, 0xc0,
      0x01, 0x00, 0x04, 0x68, 0xce, 0x38, 0x80,
  };
  std::vector<std::vector<uint8_t>> sps, pps;
  auto st = BitstreamUtil::ExtractH264ParameterSets(avcc, &sps, &pps);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  ASSERT_EQ(sps.size(), 1u);
  ASSERT_EQ(pps.size(), 1u);
  EXPECT_EQ(sps[0].size(), 3u);
  EXPECT_EQ(pps[0].size(), 4u);

  sherpa_onnx::video::BitstreamUtil::AnnexBCsd csd;
  ASSERT_TRUE(
      BitstreamUtil::MakeAnnexBCsd(sherpa_onnx::video::VideoCodec::H264, avcc,
                                   &csd)
          .ok);
  ASSERT_EQ(csd.csd0.size(), 7u);
  ASSERT_EQ(csd.csd1.size(), 8u);
  EXPECT_EQ(csd.csd0[0], 0);
  EXPECT_EQ(csd.csd0[3], 1);
  EXPECT_EQ(csd.csd0[4], 0x67);
  EXPECT_EQ(csd.csd1[4], 0x68);
}

TEST(BitstreamUtil, HevcIrapIsKey) {
  // Annex-B IDR_W_RADL type 19: first byte (19 << 1) = 38
  std::vector<uint8_t> au = {0x00, 0x00, 0x00, 0x01, 0x26, 0x01};
  NalInfo info =
      BitstreamUtil::InspectHevcAccessUnit(au.data(), au.size(), false);
  EXPECT_TRUE(info.isKey);
}

namespace {

using sherpa_onnx::video::VideoCodec;

/** hvcC with VPS x1, SPS x2, PPS x2 and a prefix SEI (never copied to csd). */
std::vector<uint8_t> MakeHvcc(int lengthSizeMinusOne) {
  std::vector<uint8_t> v(22, 0);
  v[0] = 1;
  v[21] = static_cast<uint8_t>(0x08 | (lengthSizeMinusOne & 3));
  auto array = [&v](uint8_t type, std::vector<std::vector<uint8_t>> nals) {
    v.push_back(static_cast<uint8_t>(0x80 | type));
    v.push_back(0);
    v.push_back(static_cast<uint8_t>(nals.size()));
    for (const auto& n : nals) {
      v.push_back(static_cast<uint8_t>(n.size() >> 8));
      v.push_back(static_cast<uint8_t>(n.size()));
      v.insert(v.end(), n.begin(), n.end());
    }
  };
  v.push_back(4);  // numOfArrays
  array(32, {{0x40, 0x01, 0x0c, 0x01}});
  array(33, {{0x42, 0x01, 0x01}, {0x42, 0x01, 0x02, 0x03}});
  array(34, {{0x44, 0x01, 0xc1}, {0x44, 0x01}});
  array(39, {{0x4e, 0x01, 0x99}});
  return v;
}

}  // namespace

TEST(BitstreamUtil, HevcCsdIsStartCodedVpsSpsPpsInOneBuffer) {
  for (int lenMinus1 : {3, 1}) {
    SCOPED_TRACE(lenMinus1);
    const auto hvcc = MakeHvcc(lenMinus1);
    BitstreamUtil::AnnexBCsd csd;
    ASSERT_TRUE(BitstreamUtil::MakeAnnexBCsd(VideoCodec::Hevc, hvcc, &csd).ok);
    const std::vector<uint8_t> expected = {
        0, 0, 0, 1, 0x40, 0x01, 0x0c, 0x01,        // VPS
        0, 0, 0, 1, 0x42, 0x01, 0x01,              // SPS 1
        0, 0, 0, 1, 0x42, 0x01, 0x02, 0x03,        // SPS 2
        0, 0, 0, 1, 0x44, 0x01, 0xc1,              // PPS 1
        0, 0, 0, 1, 0x44, 0x01,                    // PPS 2
    };
    EXPECT_EQ(csd.csd0, expected);
    EXPECT_TRUE(csd.csd1.empty());
  }
}

TEST(BitstreamUtil, HevcCsdTruncatedRecordFallsBackToRawConfig) {
  auto hvcc = MakeHvcc(3);
  hvcc.resize(hvcc.size() - 2);
  BitstreamUtil::AnnexBCsd csd;
  ASSERT_TRUE(BitstreamUtil::MakeAnnexBCsd(VideoCodec::Hevc, hvcc, &csd).ok);
  EXPECT_EQ(csd.csd0, hvcc);
}

TEST(BitstreamUtil, NalLengthSizeFromRecord) {
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::Hevc, MakeHvcc(3)), 4);
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::Hevc, MakeHvcc(1)), 2);
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::Hevc, MakeHvcc(0)), 1);
  // avcC: byte 4 is 0b111111xx.
  std::vector<uint8_t> avcc = {0x01, 0x64, 0x00, 0x1e, 0xfe, 0xe1, 0x00, 0x00};
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::H264, avcc), 3);
  // Not a record: default is 4.
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::Hevc, {}), 4);
  EXPECT_EQ(BitstreamUtil::NalLengthSize(VideoCodec::Hevc, {0, 0, 0, 1, 0x40}), 4);
}

TEST(BitstreamUtil, SampleToAnnexBHonoursLengthSize) {
  // Two NALs: IDR slice (type 19) and a trailing SEI.
  const std::vector<uint8_t> nal1 = {0x26, 0x01, 0xaf, 0x08};
  const std::vector<uint8_t> nal2 = {0x50, 0x01, 0x07};
  const std::vector<uint8_t> expected = {0, 0, 0, 1, 0x26, 0x01, 0xaf, 0x08,
                                         0, 0, 0, 1, 0x50, 0x01, 0x07};
  for (int lenMinus1 : {3, 1}) {
    SCOPED_TRACE(lenMinus1);
    const int w = lenMinus1 + 1;
    std::vector<uint8_t> sample;
    for (const auto* n : {&nal1, &nal2}) {
      for (int b = w - 1; b >= 0; --b) {
        sample.push_back(static_cast<uint8_t>(n->size() >> (8 * b)));
      }
      sample.insert(sample.end(), n->begin(), n->end());
    }
    std::vector<uint8_t> out;
    bool converted = false;
    ASSERT_TRUE(BitstreamUtil::SampleToAnnexB(VideoCodec::Hevc,
                                              MakeHvcc(lenMinus1), sample.data(),
                                              sample.size(), &out, &converted)
                    .ok);
    EXPECT_TRUE(converted);
    EXPECT_EQ(out, expected);
  }
}

TEST(BitstreamUtil, SampleToAnnexBLeavesAnnexBAndVp9Alone) {
  const std::vector<uint8_t> annexb = {0, 0, 0, 1, 0x26, 0x01, 0xaf, 0x08};
  std::vector<uint8_t> out;
  bool converted = true;
  ASSERT_TRUE(BitstreamUtil::SampleToAnnexB(VideoCodec::Hevc, MakeHvcc(3),
                                            annexb.data(), annexb.size(), &out,
                                            &converted)
                  .ok);
  EXPECT_FALSE(converted);
  // A VP9 frame whose first bytes look like a length must not be rewritten.
  const std::vector<uint8_t> vp9 = {0x00, 0x00, 0x00, 0x02, 0x82, 0x49};
  ASSERT_TRUE(BitstreamUtil::SampleToAnnexB(VideoCodec::Vp9, {}, vp9.data(),
                                            vp9.size(), &out, &converted)
                  .ok);
  EXPECT_FALSE(converted);
}

// `SampleToAnnexBInto` writes the same bytes as `SampleToAnnexB`, straight into
// a buffer of the caller's.
TEST(BitstreamUtil, SampleToAnnexBIntoMatchesTheVectorVersion) {
  const std::vector<uint8_t> nal1 = {0x26, 0x01, 0xaf, 0x08};
  const std::vector<uint8_t> nal2 = {0x50, 0x01, 0x07};
  for (int lenMinus1 : {3, 1}) {
    SCOPED_TRACE(lenMinus1);
    const int w = lenMinus1 + 1;
    std::vector<uint8_t> sample;
    for (const auto* n : {&nal1, &nal2}) {
      for (int b = w - 1; b >= 0; --b) {
        sample.push_back(static_cast<uint8_t>(n->size() >> (8 * b)));
      }
      sample.insert(sample.end(), n->begin(), n->end());
    }
    std::vector<uint8_t> vec;
    bool conv1 = false;
    ASSERT_TRUE(BitstreamUtil::SampleToAnnexB(VideoCodec::Hevc, MakeHvcc(lenMinus1),
                                              sample.data(), sample.size(), &vec, &conv1)
                    .ok);
    std::vector<uint8_t> dst(64, 0xEE);
    size_t written = 0;
    bool conv2 = false;
    ASSERT_TRUE(BitstreamUtil::SampleToAnnexBInto(VideoCodec::Hevc, MakeHvcc(lenMinus1),
                                                  sample.data(), sample.size(), dst.data(),
                                                  dst.size(), &written, &conv2)
                    .ok);
    EXPECT_TRUE(conv2);
    ASSERT_EQ(written, vec.size());
    EXPECT_TRUE(std::equal(vec.begin(), vec.end(), dst.begin()));
    EXPECT_EQ(dst[written], 0xEE);  // nothing written past the sample
    // A buffer one byte short fails instead of overrunning.
    std::vector<uint8_t> tight(vec.size() - 1, 0);
    EXPECT_FALSE(BitstreamUtil::SampleToAnnexBInto(VideoCodec::Hevc, MakeHvcc(lenMinus1),
                                                   sample.data(), sample.size(), tight.data(),
                                                   tight.size(), &written, &conv2)
                     .ok);
  }
  // Annex-B and VP9 are not converted and `dst` stays untouched.
  const std::vector<uint8_t> annexb = {0, 0, 0, 1, 0x26, 0x01, 0xaf, 0x08};
  std::vector<uint8_t> dst(16, 0xEE);
  size_t written = 99;
  bool converted = true;
  ASSERT_TRUE(BitstreamUtil::SampleToAnnexBInto(VideoCodec::Hevc, MakeHvcc(3), annexb.data(),
                                                annexb.size(), dst.data(), dst.size(),
                                                &written, &converted)
                  .ok);
  EXPECT_FALSE(converted);
  EXPECT_EQ(written, 0u);
  EXPECT_EQ(dst[0], 0xEE);
}

// A NAL of 256..511 bytes has a length prefix `00 00 01 xx`, which is also how
// a 3-byte Annex-B start code begins. A sample that walks exactly as
// length-prefixed NAL units is length-prefixed.
TEST(BitstreamUtil, LengthPrefixLookingLikeStartCodeIsStillLengthPrefixed) {
  std::vector<uint8_t> sample = {0x00, 0x00, 0x01, 0x2C};  // 300-byte NAL
  sample.push_back(0x4E);
  sample.push_back(0x01);
  sample.resize(4 + 300, 0x55);
  const std::vector<uint8_t> tail = {0x00, 0x00, 0x00, 0x03, 0x02, 0x01, 0x99};
  sample.insert(sample.end(), tail.begin(), tail.end());
  ASSERT_TRUE(BitstreamUtil::LooksAnnexB(sample.data(), sample.size()));
  EXPECT_TRUE(BitstreamUtil::LooksAvcc(sample.data(), sample.size()));
  EXPECT_TRUE(
      BitstreamUtil::LooksLengthPrefixed(sample.data(), sample.size(), 4));
  std::vector<uint8_t> annexb;
  bool converted = false;
  ASSERT_TRUE(BitstreamUtil::SampleToAnnexB(
                  sherpa_onnx::video::VideoCodec::Hevc, {}, sample.data(),
                  sample.size(), &annexb, &converted)
                  .ok);
  EXPECT_TRUE(converted);
  EXPECT_EQ(annexb.size(), sample.size());  // both NAL prefixes become 4 bytes
}

TEST(BitstreamUtil, AnnexBSampleIsNotLengthPrefixed) {
  const std::vector<uint8_t> annexb = {0x00, 0x00, 0x00, 0x01, 0x40, 0x01, 0x0c,
                                       0x00, 0x00, 0x01, 0x42, 0x01, 0x01};
  EXPECT_FALSE(BitstreamUtil::LooksLengthPrefixed(annexb.data(), annexb.size(), 4));
  EXPECT_FALSE(BitstreamUtil::LooksAvcc(annexb.data(), annexb.size()));
}

TEST(BitstreamUtil, StripHevcParameterSetsKeepsTheSlices) {
  // VPS (32), SPS (33), PPS (34), IDR slice (19), then a prefix SEI (39).
  const std::vector<std::vector<uint8_t>> nals = {
      {0x40, 0x01, 0xAA}, {0x42, 0x01, 0xBB, 0xCC}, {0x44, 0x01, 0xDD},
      {0x26, 0x01, 0x11, 0x22, 0x33}, {0x4E, 0x01, 0x55}};
  std::vector<uint8_t> annexb, lp, wantAnnexb, wantLp;
  for (size_t i = 0; i < nals.size(); ++i) {
    const bool keep = i >= 3;
    annexb.insert(annexb.end(), {0, 0, 0, 1});
    annexb.insert(annexb.end(), nals[i].begin(), nals[i].end());
    lp.insert(lp.end(), {0, 0, 0, static_cast<uint8_t>(nals[i].size())});
    lp.insert(lp.end(), nals[i].begin(), nals[i].end());
    if (keep) {
      wantAnnexb.insert(wantAnnexb.end(), {0, 0, 0, 1});
      wantAnnexb.insert(wantAnnexb.end(), nals[i].begin(), nals[i].end());
      wantLp.insert(wantLp.end(), {0, 0, 0, static_cast<uint8_t>(nals[i].size())});
      wantLp.insert(wantLp.end(), nals[i].begin(), nals[i].end());
    }
  }
  std::vector<uint8_t> out;
  bool stripped = false;
  ASSERT_TRUE(BitstreamUtil::StripHevcParameterSets(annexb.data(), annexb.size(),
                                                    true, 4, &out, &stripped)
                  .ok);
  EXPECT_TRUE(stripped);
  EXPECT_EQ(out, wantAnnexb);
  out.clear();
  stripped = false;
  ASSERT_TRUE(BitstreamUtil::StripHevcParameterSets(lp.data(), lp.size(), false,
                                                    4, &out, &stripped)
                  .ok);
  EXPECT_TRUE(stripped);
  EXPECT_EQ(out, wantLp);
  // A sample without parameter sets is left alone.
  out.clear();
  stripped = true;
  ASSERT_TRUE(BitstreamUtil::StripHevcParameterSets(
                  wantLp.data(), wantLp.size(), false, 4, &out, &stripped)
                  .ok);
  EXPECT_FALSE(stripped);
  EXPECT_TRUE(out.empty());
}

// ---------------------------------------------------------------------------
// H.264 SPS VUI colour (MP4 / MOV without a `colr` box carry it only there).
// ---------------------------------------------------------------------------

namespace {

class BitWriter {
 public:
  void Bits(uint32_t v, int n) {
    for (int i = n - 1; i >= 0; --i) Push((v >> i) & 1u);
  }
  void Ue(uint32_t v) {
    const uint32_t x = v + 1;
    int len = 0;
    while ((x >> len) > 1) ++len;
    Bits(0, len);
    Bits(x, len + 1);
  }
  void Se(int v) { Ue(v > 0 ? static_cast<uint32_t>(2 * v - 1) : static_cast<uint32_t>(-2 * v)); }
  std::vector<uint8_t> Bytes() {
    Push(1);  // rbsp stop bit
    while (n_ % 8 != 0) Push(0);
    return buf_;
  }

 private:
  void Push(uint32_t b) {
    if (n_ % 8 == 0) buf_.push_back(0);
    if (b) buf_.back() |= static_cast<uint8_t>(0x80u >> (n_ % 8));
    ++n_;
  }
  std::vector<uint8_t> buf_;
  size_t n_ = 0;
};

struct VuiSpec {
  int profile = 66;
  bool scalingMatrix = false;
  bool aspect = false;       // aspect_ratio_idc 255 with explicit SAR
  bool overscan = false;
  bool signalType = true;
  bool fullRange = false;
  bool described = true;
  int primaries = 1, transfer = 1, matrix = 1;
  bool vui = true;
};

/** avcC record around one SPS built from `s`. */
std::vector<uint8_t> AvccWithSps(const VuiSpec& s, size_t cut = 0) {
  BitWriter w;
  w.Bits(s.profile, 8);
  w.Bits(0, 8);
  w.Bits(30, 8);
  w.Ue(0);  // sps id
  if (s.profile >= 100) {
    w.Ue(1);  // chroma_format_idc
    w.Ue(0);
    w.Ue(0);
    w.Bits(0, 1);
    w.Bits(s.scalingMatrix ? 1 : 0, 1);
    if (s.scalingMatrix) {
      for (int i = 0; i < 8; ++i) {
        const bool present = i == 0 || i == 6;
        w.Bits(present ? 1 : 0, 1);
        if (present) {
          const int n = i < 6 ? 16 : 64;
          w.Se(-3);  // next = 5
          for (int j = 1; j < n && j < 4; ++j) w.Se(2);
          // The rest of the list: nextScale 11 -> 0 ends it (delta -11).
          w.Se(-11);
        }
      }
    }
  }
  w.Ue(0);  // log2_max_frame_num_minus4
  w.Ue(1);  // poc type 1
  w.Bits(0, 1);
  w.Se(-1);
  w.Se(2);
  w.Ue(2);
  w.Se(1);
  w.Se(-1);
  w.Ue(4);       // max_num_ref_frames
  w.Bits(0, 1);  // gaps
  w.Ue(9);
  w.Ue(7);
  w.Bits(0, 1);  // frame_mbs_only = 0
  w.Bits(1, 1);  // mb_adaptive
  w.Bits(1, 1);  // direct_8x8
  w.Bits(1, 1);  // cropping
  w.Ue(0); w.Ue(1); w.Ue(0); w.Ue(2);
  w.Bits(s.vui ? 1 : 0, 1);
  if (s.vui) {
    w.Bits(s.aspect ? 1 : 0, 1);
    if (s.aspect) {
      w.Bits(255, 8);
      w.Bits(16, 16);
      w.Bits(9, 16);
    }
    w.Bits(s.overscan ? 1 : 0, 1);
    if (s.overscan) w.Bits(1, 1);
    w.Bits(s.signalType ? 1 : 0, 1);
    if (s.signalType) {
      w.Bits(5, 3);
      w.Bits(s.fullRange ? 1 : 0, 1);
      w.Bits(s.described ? 1 : 0, 1);
      if (s.described) {
        w.Bits(s.primaries, 8);
        w.Bits(s.transfer, 8);
        w.Bits(s.matrix, 8);
      }
    }
    w.Bits(0, 1);  // chroma_loc_info_present
  }
  std::vector<uint8_t> rbsp = w.Bytes();
  if (cut > 0 && cut < rbsp.size()) rbsp.resize(rbsp.size() - cut);
  std::vector<uint8_t> nal = {0x67};
  nal.insert(nal.end(), rbsp.begin(), rbsp.end());
  std::vector<uint8_t> avcc = {1, 66, 0, 30, 0xff, 0xe1,
                               static_cast<uint8_t>(nal.size() >> 8),
                               static_cast<uint8_t>(nal.size() & 0xff)};
  avcc.insert(avcc.end(), nal.begin(), nal.end());
  avcc.insert(avcc.end(), {1, 0, 1, 0x68});  // one PPS
  return avcc;
}

}  // namespace

using sherpa_onnx::video::ColorDescription;

TEST(BitstreamUtil, H264SpsVuiColourBaseline) {
  VuiSpec s;
  ColorDescription c;
  ASSERT_TRUE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(s), &c));
  EXPECT_EQ(c, (ColorDescription{1, 1, 1, 1}));
}

TEST(BitstreamUtil, H264SpsVuiColourSkipsAspectOverscanScalingLists) {
  VuiSpec s;
  s.profile = 100;
  s.scalingMatrix = true;
  s.aspect = true;
  s.overscan = true;
  s.fullRange = true;
  s.primaries = 9;
  s.transfer = 16;
  s.matrix = 9;
  ColorDescription c;
  ASSERT_TRUE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(s), &c));
  EXPECT_EQ(c, (ColorDescription{9, 16, 9, 2}));
}

TEST(BitstreamUtil, H264SpsVuiRangeWithoutColourDescription) {
  VuiSpec s;
  s.described = false;
  s.fullRange = true;
  ColorDescription c;
  ASSERT_TRUE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(s), &c));
  EXPECT_EQ(c, (ColorDescription{2, 2, 2, 2}));
}

TEST(BitstreamUtil, H264SpsWithoutVuiOrSignalTypeStaysUnspecified) {
  ColorDescription c;
  VuiSpec noVui;
  noVui.vui = false;
  ASSERT_TRUE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(noVui), &c));
  EXPECT_FALSE(c.any());
  VuiSpec noSignal;
  noSignal.signalType = false;
  c = ColorDescription{};
  ASSERT_TRUE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(noSignal), &c));
  EXPECT_FALSE(c.any());
}

TEST(BitstreamUtil, H264SpsColourRejectsTruncatedAndKeepsOutput) {
  VuiSpec s;
  ColorDescription c{7, 7, 7, 1};
  EXPECT_FALSE(BitstreamUtil::ReadH264SpsColour(AvccWithSps(s, 3), &c));
  EXPECT_EQ(c, (ColorDescription{7, 7, 7, 1}));
  EXPECT_FALSE(BitstreamUtil::ReadH264SpsColour({1, 2, 3}, &c));
}

TEST(BitstreamUtil, FillUnspecifiedColourContainerWins) {
  using sherpa_onnx::video::FillUnspecifiedColour;
  const ColorDescription vui{1, 1, 1, 1};
  // Nothing from the container: the VUI fills everything.
  EXPECT_EQ(FillUnspecifiedColour(ColorDescription{}, vui), vui);
  // A tagged field is never replaced, the unspecified ones are filled.
  EXPECT_EQ(FillUnspecifiedColour(ColorDescription{6, 2, 2, 0}, vui),
            (ColorDescription{6, 1, 1, 1}));
  EXPECT_EQ(FillUnspecifiedColour(ColorDescription{6, 6, 6, 2}, vui),
            (ColorDescription{6, 6, 6, 2}));
  // An empty VUI changes nothing.
  EXPECT_EQ(FillUnspecifiedColour(ColorDescription{9, 18, 9, 1}, ColorDescription{}),
            (ColorDescription{9, 18, 9, 1}));
}
