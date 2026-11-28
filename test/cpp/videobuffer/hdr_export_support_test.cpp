// E25 getHdrExportSupport(): the export's own encoder input decision over a
// device's HEVC encoders, for the provider sets of the devices in the plan
// (the A03's Unisoc encoders, a FEATURE_HdrEditing encoder, the MediaTek
// phone's Main-only encoder, Apple VideoToolbox).

#include "encode/HdrExportSupport.h"

#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;
using sherpa_onnx::codec::Direction;
using sherpa_onnx::codec::Media;
using sherpa_onnx::codec::Origin;
using sherpa_onnx::codec::Provider;
using sherpa_onnx::codec::Tier;

namespace {

Provider Hevc(const std::string& name, Tier tier, int maxBits, bool hdrEditing) {
  Provider p;
  p.media = Media::Video;
  p.dir = Direction::Encode;
  p.codec = "hevc";
  p.tier = tier;
  p.origin = Origin::Platform;
  p.name = name;
  p.caps.maxBitDepth = 8;
  p.caps.maxBitDepthGpu = maxBits;
  p.caps.hdrEditing = hdrEditing;
  return p;
}

}  // namespace

TEST(HdrExportSupport, TheA03HasNoTenBitEncoderInput) {
  // G4: OMX.sprd.h265.encoder and c2.android.hevc.encoder, no hdr-editing, Main only.
  const auto s = QueryHdrExportSupportOn(
      EncoderHost::Android, 33,
      {Hevc("OMX.sprd.h265.encoder", Tier::Hardware, 8, false),
       Hevc("c2.android.hevc.encoder", Tier::Software, 8, false)},
      nullptr, false);
  EXPECT_FALSE(s.hlg);
  EXPECT_FALSE(s.pq);
  EXPECT_FALSE(s.dolbyVision);
  EXPECT_NE(s.reason.find("OMX.sprd.h265.encoder"), std::string::npos) << s.reason;
  EXPECT_NE(s.reason.find("FEATURE_HdrEditing"), std::string::npos) << s.reason;
  EXPECT_NE(HdrExportSupportToJson(s).find("\"hlg\":false"), std::string::npos);
}

TEST(HdrExportSupport, AnHdrEditingMain10EncoderOnApi33) {
  const std::vector<Provider> ps = {Hevc("c2.android.hevc.encoder", Tier::Software, 8, false),
                                    Hevc("c2.qti.hevc.encoder", Tier::Hardware, 10, true)};
  const auto s = QueryHdrExportSupportOn(EncoderHost::Android, 33, ps, nullptr, false);
  EXPECT_TRUE(s.hlg);
  EXPECT_TRUE(s.pq);
  EXPECT_EQ(s.hlgEncoder, "c2.qti.hevc.encoder");
  EXPECT_EQ(s.pqEncoder, "c2.qti.hevc.encoder");
  EXPECT_FALSE(s.dolbyVision) << "no Dolby Vision regeneration on Android";
  // Below API 33 the 10-bit Surface is refused (FEATURE_HdrEditing is API 33).
  EXPECT_FALSE(QueryHdrExportSupportOn(EncoderHost::Android, 32, ps, nullptr, false).hlg);
  // hdr-editing without a 10-bit profile, or a Main10 profile without hdr-editing
  // (the MediaTek phone's encoder writes 8 bits from a 1010102 Surface): no.
  EXPECT_FALSE(QueryHdrExportSupportOn(EncoderHost::Android, 36,
                                       {Hevc("x", Tier::Hardware, 8, true)}, nullptr, false)
                   .hlg);
  EXPECT_FALSE(QueryHdrExportSupportOn(EncoderHost::Android, 36,
                                       {Hevc("c2.mtk.hevc.encoder", Tier::Hardware, 10, false)},
                                       nullptr, false)
                   .hlg);
}

TEST(HdrExportSupport, AnHlgEditingEncoderOnApi35WritesHlgOnly) {
  Provider hlgOnly = Hevc("c2.vendor.hevc.encoder", Tier::Hardware, 10, false);
  hlgOnly.caps.hlgEditing = true;
  auto s = QueryHdrExportSupportOn(EncoderHost::Android, 35, {hlgOnly}, nullptr, false);
  EXPECT_TRUE(s.hlg);
  EXPECT_FALSE(s.pq);
  EXPECT_EQ(s.hlgEncoder, "c2.vendor.hevc.encoder");
  EXPECT_EQ(s.pqEncoder, "");
  EXPECT_NE(s.reason.find("no PQ"), std::string::npos) << s.reason;
  // FEATURE_HlgEditing is API 35: on 34 nothing.
  EXPECT_FALSE(QueryHdrExportSupportOn(EncoderHost::Android, 34, {hlgOnly}, nullptr, false).hlg);
  // With an hdr-editing encoder after it, PQ comes from that one.
  s = QueryHdrExportSupportOn(EncoderHost::Android, 35,
                              {hlgOnly, Hevc("c2.qti.hevc.encoder", Tier::Hardware, 10, true)},
                              nullptr, false);
  EXPECT_TRUE(s.hlg);
  EXPECT_TRUE(s.pq);
  // An HLG export picks the first encoder by rank that writes HLG, a PQ export
  // the first that writes PQ: not the same one here.
  EXPECT_EQ(s.hlgEncoder, "c2.vendor.hevc.encoder");
  EXPECT_EQ(s.pqEncoder, "c2.qti.hevc.encoder");
  EXPECT_NE(HdrExportSupportToJson(s).find("\"hlgEncoder\":\"c2.vendor.hevc.encoder\""),
            std::string::npos);
}

TEST(HdrExportSupport, VideoToolboxNeedsAMain10Session) {
  const std::vector<Provider> ps = {Hevc("vt.hw", Tier::Hardware, 10, false)};
  auto s = QueryHdrExportSupportOn(EncoderHost::Apple, 0, ps,
                                   [](const std::string&) { return true; }, true);
  EXPECT_TRUE(s.hlg);
  EXPECT_TRUE(s.dolbyVision);
  EXPECT_NE(s.reason.find("x420"), std::string::npos) << s.reason;
  s = QueryHdrExportSupportOn(EncoderHost::Apple, 0, ps, [](const std::string&) { return false; },
                              true);
  EXPECT_FALSE(s.hlg);
  EXPECT_FALSE(s.dolbyVision) << "no Dolby Vision without keep-HDR";
  EXPECT_NE(s.reason.find("no HEVC Main10 session"), std::string::npos);
  // No HEVC encoder at all.
  EXPECT_EQ(QueryHdrExportSupportOn(EncoderHost::Apple, 0, {}, nullptr, false).reason,
            "no HEVC encoder");
}

// An encoder that accepted Main10 and wrote Main (the export's SPS check) is
// left out of the answer from then on, so getHdrExportSupport and the export
// agree; the next 10-bit encoder answers instead.
TEST(HdrExportSupport, AnEncoderThatWroteEightBitsIsLeftOut) {
  ClearEightBitTenBitEncodersForTests();
  const std::vector<Provider> ps = {Hevc("c2.vendor.hevc.encoder", Tier::Hardware, 10, true),
                                    Hevc("c2.other.hevc.encoder", Tier::Hardware, 10, true)};
  auto s = QueryHdrExportSupportOn(EncoderHost::Android, 33, ps, nullptr, false);
  ASSERT_TRUE(s.hlg);
  EXPECT_EQ(s.hlgEncoder, "c2.vendor.hevc.encoder");
  RecordEightBitTenBitEncoder("c2.vendor.hevc.encoder");
  EXPECT_TRUE(WroteEightBitForTenBit("c2.vendor.hevc.encoder"));
  s = QueryHdrExportSupportOn(EncoderHost::Android, 33, ps, nullptr, false);
  EXPECT_TRUE(s.hlg);
  EXPECT_EQ(s.hlgEncoder, "c2.other.hevc.encoder");
  s = QueryHdrExportSupportOn(EncoderHost::Android, 33, {ps[0]}, nullptr, false);
  EXPECT_FALSE(s.hlg);
  EXPECT_FALSE(s.pq);
  EXPECT_NE(s.reason.find("8-bit"), std::string::npos) << s.reason;
  ClearEightBitTenBitEncodersForTests();
}
