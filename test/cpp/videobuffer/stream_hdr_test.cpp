// E25 detection from stream bytes: HEVC SEI (mastering display, content light
// level) with emulation prevention, length-prefixed and Annex-B access units,
// hvcC arrays, the Dolby Vision configuration record, Apple's `logs` atom.

#include "demux/StreamHdr.h"

#include <cstring>
#include <string>
#include <vector>

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

namespace {

void Be16(std::vector<uint8_t>* b, uint32_t v) {
  b->push_back(static_cast<uint8_t>(v >> 8));
  b->push_back(static_cast<uint8_t>(v));
}
void Be32(std::vector<uint8_t>* b, uint32_t v) {
  Be16(b, v >> 16);
  Be16(b, v & 0xffff);
}

/** A prefix SEI NAL with MDCV (P3, 1000 / 0.0001 cd/m2) and CLLI (1000, 400). */
std::vector<uint8_t> SeiNal() {
  std::vector<uint8_t> payload;
  for (uint32_t v : {13250u, 34500u, 7500u, 3000u, 34000u, 16000u, 15635u, 16450u}) Be16(&payload, v);
  Be32(&payload, 10000000);
  Be32(&payload, 1);
  std::vector<uint8_t> rbsp = {137, 24};
  rbsp.insert(rbsp.end(), payload.begin(), payload.end());
  rbsp.push_back(144);
  rbsp.push_back(4);
  Be16(&rbsp, 1000);
  Be16(&rbsp, 400);
  rbsp.push_back(0x80);
  // Emulation prevention: 00 00 0x (x <= 3) gets a 03.
  std::vector<uint8_t> nal = {39 << 1, 1};
  int zeros = 0;
  for (uint8_t c : rbsp) {
    if (zeros >= 2 && c <= 3) {
      nal.push_back(3);
      zeros = 0;
    }
    nal.push_back(c);
    zeros = c == 0 ? zeros + 1 : 0;
  }
  return nal;
}

void ExpectHdr(const HdrStaticInfo& h) {
  ASSERT_TRUE(h.hasMastering);
  EXPECT_NEAR(h.maxLuminance, 1000.0, 1e-9);
  EXPECT_NEAR(h.minLuminance, 0.0001, 1e-12);
  EXPECT_NEAR(h.primaries[0], 0.68, 1e-9) << "red x";
  EXPECT_NEAR(h.primaries[3], 0.69, 1e-9) << "green y";
  EXPECT_NEAR(h.primaries[4], 0.15, 1e-9) << "blue x";
  EXPECT_NEAR(h.primaries[6], 0.3127, 1e-9) << "white x";
  ASSERT_TRUE(h.hasContentLight);
  EXPECT_EQ(h.maxCll, 1000);
  EXPECT_EQ(h.maxFall, 400);
}

}  // namespace

TEST(StreamHdr, SeiWithEmulationPrevention) {
  const std::vector<uint8_t> nal = SeiNal();
  // The luminance 1 (00 00 00 01) needs an emulation prevention byte.
  bool epb = false;
  for (size_t i = 2; i + 2 < nal.size(); ++i) {
    if (nal[i] == 0 && nal[i + 1] == 0 && nal[i + 2] == 3) epb = true;
  }
  ASSERT_TRUE(epb);
  HdrStaticInfo h;
  ASSERT_TRUE(ParseHevcHdrSei(nal.data(), nal.size(), &h));
  ExpectHdr(h);
  // Not an SEI NAL, or a truncated payload: nothing.
  std::vector<uint8_t> sps = nal;
  sps[0] = 33 << 1;
  HdrStaticInfo none;
  EXPECT_FALSE(ParseHevcHdrSei(sps.data(), sps.size(), &none));
  std::vector<uint8_t> cut(nal.begin(), nal.begin() + 10);
  EXPECT_FALSE(ParseHevcHdrSei(cut.data(), cut.size(), &none));
  EXPECT_FALSE(none.hasMastering);
}

TEST(StreamHdr, AccessUnitsAndConfigRecords) {
  const std::vector<uint8_t> nal = SeiNal();
  const std::vector<uint8_t> vps = {32 << 1, 1, 0x0c, 0x01};
  // Length-prefixed (4).
  std::vector<uint8_t> au;
  for (const auto* n : {&vps, &nal}) {
    Be32(&au, static_cast<uint32_t>(n->size()));
    au.insert(au.end(), n->begin(), n->end());
  }
  HdrStaticInfo a;
  ScanHevcAccessUnitForHdr(au.data(), au.size(), 4, &a);
  ExpectHdr(a);
  // Annex-B with 3- and 4-byte start codes.
  std::vector<uint8_t> annexb = {0, 0, 0, 1};
  annexb.insert(annexb.end(), vps.begin(), vps.end());
  annexb.insert(annexb.end(), {0, 0, 1});
  annexb.insert(annexb.end(), nal.begin(), nal.end());
  HdrStaticInfo b;
  ScanHevcAccessUnitForHdr(annexb.data(), annexb.size(), 0, &b);
  ExpectHdr(b);
  // hvcC: 22 header bytes, then arrays (type, count, length-prefixed NALs).
  std::vector<uint8_t> hvcc(22, 0);
  hvcc[0] = 1;
  hvcc.push_back(2);  // arrays
  hvcc.push_back(32);
  Be16(&hvcc, 1);
  Be16(&hvcc, static_cast<uint32_t>(vps.size()));
  hvcc.insert(hvcc.end(), vps.begin(), vps.end());
  hvcc.push_back(39);
  Be16(&hvcc, 1);
  Be16(&hvcc, static_cast<uint32_t>(nal.size()));
  hvcc.insert(hvcc.end(), nal.begin(), nal.end());
  HdrStaticInfo c;
  ScanHevcConfigForHdr(hvcc.data(), hvcc.size(), &c);
  ExpectHdr(c);
  // The container's values win: a scan never overwrites what is there.
  HdrStaticInfo d;
  d.hasMastering = true;
  d.maxLuminance = 4000;
  ScanHevcConfigForHdr(hvcc.data(), hvcc.size(), &d);
  EXPECT_DOUBLE_EQ(d.maxLuminance, 4000);
  EXPECT_EQ(d.maxCll, 1000) << "the content light level was missing, so the SEI's is taken";
}

TEST(StreamHdr, DolbyVisionRecord) {
  // profile 8, level 3, rpu + bl, compatibility 4 (HLG).
  const uint16_t v = (8 << 9) | (3 << 3) | (1 << 2) | 1;
  const uint8_t rec[24] = {1, 0, static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v), 4 << 4};
  DolbyVisionConfig dv;
  ASSERT_TRUE(ParseDolbyVisionRecord(rec, sizeof(rec), &dv));
  EXPECT_EQ(dv.profile, 8);
  EXPECT_EQ(dv.level, 3);
  EXPECT_TRUE(dv.rpu);
  EXPECT_FALSE(dv.enhancementLayer);
  EXPECT_TRUE(dv.baseLayer);
  EXPECT_EQ(dv.compatibility, 4);
  EXPECT_FALSE(ParseDolbyVisionRecord(rec, 3, &dv));
}

TEST(StreamHdr, AppleLogAtomInTheSampleEntry) {
  EXPECT_EQ(LogCurveFromName("com.apple.rec2020.apple-log", 27), StreamLogCurve::AppleLog);
  EXPECT_EQ(LogCurveFromName("com.apple.apple-wide-gamut.apple-log", 36),
            StreamLogCurve::AppleLog2);
  EXPECT_EQ(LogCurveFromName("com.example.log", 15), StreamLogCurve::None);
  // A moov with one video trak: mdia(hdlr vide, minf(stbl(stsd(hvc1(..., logs))))).
  auto box = [](const char* t, const std::vector<uint8_t>& payload) {
    std::vector<uint8_t> b;
    Be32(&b, static_cast<uint32_t>(payload.size() + 8));
    b.insert(b.end(), t, t + 4);
    b.insert(b.end(), payload.begin(), payload.end());
    return b;
  };
  const std::string name = "com.apple.rec2020.apple-log";
  std::vector<uint8_t> entry(78, 0);
  const auto logs = box("logs", std::vector<uint8_t>(name.begin(), name.end()));
  entry.insert(entry.end(), logs.begin(), logs.end());
  std::vector<uint8_t> stsdPayload = {0, 0, 0, 0, 0, 0, 0, 1};
  const auto hvc1 = box("hvc1", entry);
  stsdPayload.insert(stsdPayload.end(), hvc1.begin(), hvc1.end());
  std::vector<uint8_t> hdlr(12, 0);
  const char* vide = "vide";
  std::memcpy(hdlr.data() + 8, vide, 4);
  std::vector<uint8_t> mdia = box("hdlr", hdlr);
  const auto minf = box("minf", box("stbl", box("stsd", stsdPayload)));
  mdia.insert(mdia.end(), minf.begin(), minf.end());
  const auto trak = box("trak", box("mdia", mdia));
  EXPECT_EQ(FindMovLogCurve(trak.data(), trak.size()), StreamLogCurve::AppleLog);
  // An audio trak is skipped.
  std::memcpy(hdlr.data() + 8, "soun", 4);
  std::vector<uint8_t> amdia = box("hdlr", hdlr);
  amdia.insert(amdia.end(), minf.begin(), minf.end());
  const auto atrak = box("trak", box("mdia", amdia));
  EXPECT_EQ(FindMovLogCurve(atrak.data(), atrak.size()), StreamLogCurve::None);
}
