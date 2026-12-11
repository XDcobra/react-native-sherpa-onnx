/**
 * The packed start of the Android bridge (common/LiveStartWire.h): row decoding, its malformed
 * rows, and Acquire with the starter tables the cursor starters use (today's codes per role, the
 * moved code, the rate check, the cursors handed out and the ones left behind).
 */
#include "AudioRegistry.h"
#include "LiveStartWire.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <array>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace sherpaonnx::buf;
using namespace so_live_start;

namespace {

constexpr int32_t K(BufKind k) { return static_cast<int32_t>(k); }
constexpr int32_t R(Role r) { return static_cast<int32_t>(r); }
constexpr int32_t N(Need n) { return static_cast<int32_t>(n); }
constexpr int32_t Id(StartCodesId id) { return static_cast<int32_t>(id); }

/** One packed row (LiveStartWire.h column order). */
std::array<int32_t, kSpecStride> Row(BufKind kind, Role role, Need need, int32_t rate = 0,
                                     int32_t channels = 0, int32_t flags = 0,
                                     int32_t codes = -1) {
  return {K(kind), R(role), N(need), rate, channels, flags, codes};
}

std::vector<int32_t> Pack(std::initializer_list<std::array<int32_t, kSpecStride>> rows) {
  std::vector<int32_t> out;
  for (const auto &r : rows) out.insert(out.end(), r.begin(), r.end());
  return out;
}

class LiveStartWireFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("livestartwire_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
    txt_configure_cache_dir(dir_.string());
    seg_configure_cache_dir(dir_.string());
  }
  void TearDown() override {
    for (const auto &id : audio_) pa_release_buffer(id);
    for (const auto &id : text_) txt_release_buffer(id);
    for (const auto &id : seg_) seg_release_buffer(id);
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  std::string LiveAudio(int rate = 16000) {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(rate, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg))
        << msg;
    audio_.push_back(id);
    return id;
  }
  std::string LiveText() {
    std::string id, err;
    EXPECT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    text_.push_back(id);
    return id;
  }
  std::string LiveSeg() {
    std::string id, err;
    EXPECT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
    seg_.push_back(id);
    return id;
  }
  void Finish(const std::string &audioId) {
    std::vector<float> chunk(1600, 0.25f);
    std::string code, msg;
    ASSERT_TRUE(pa_append_samples_to_live(audioId, chunk.data(), chunk.size(), 16000, &code, &msg));
    ASSERT_TRUE(pa_finalize_live(audioId, &code, &msg));
  }
  bool Move(const std::string &audioId, std::string *code) {
    std::string msg, off;
    const bool ok = pa_move_live_to_offline_resampled(audioId, 0, &off, code, &msg);
    if (ok) audio_.push_back(off);
    return ok;
  }

  fs::path dir_;
  std::vector<std::string> audio_, text_, seg_;
};

}  // namespace

// ---------------------------------------------------------------------------------------------
// Decoding
// ---------------------------------------------------------------------------------------------

TEST(LiveStartWireDecode, DecodesEveryColumn) {
  const auto packed = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 1, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Any, 0, 0, kFlagOptional,
          Id(StartCodesId::SttOnlineTextOut)),
  });
  BufSpec specs[2];
  ASSERT_FALSE(DecodeSpecs(packed.data(), packed.size(), 2, specs));
  EXPECT_EQ(specs[0].kind, BufKind::LiveAudio);
  EXPECT_EQ(specs[0].role, Role::In);
  EXPECT_EQ(specs[0].need, Need::Recording);
  EXPECT_EQ(specs[0].expect.sampleRate, 16000);
  EXPECT_EQ(specs[0].expect.channels, 1);
  EXPECT_TRUE(specs[0].openCursor);
  EXPECT_FALSE(specs[0].optional);
  EXPECT_EQ(specs[0].codes, nullptr);
  EXPECT_EQ(specs[1].kind, BufKind::LiveText);
  EXPECT_EQ(specs[1].role, Role::Out);
  EXPECT_EQ(specs[1].need, Need::Any);
  EXPECT_FALSE(specs[1].openCursor);
  EXPECT_TRUE(specs[1].optional);
  EXPECT_EQ(specs[1].codes, &so_start_codes::kSttOnlineTextOut);
}

TEST(LiveStartWireDecode, RejectsMalformedRows) {
  struct Case {
    const char *name;
    std::array<int32_t, kSpecStride> row;
  };
  const Case cases[] = {
      {"kind below range", {-1, 0, 0, 0, 0, 0, -1}},
      {"kind Invalid", {K(BufKind::Invalid), 0, 0, 0, 0, 0, -1}},
      {"role", {0, 3, 0, 0, 0, 0, -1}},
      {"need", {0, 0, 3, 0, 0, 0, -1}},
      {"flags", {0, 0, 0, 0, 0, 4, -1}},
      {"rate", {0, 0, 0, -1, 0, 0, -1}},
      {"channels", {0, 0, 0, 0, -2, 0, -1}},
      {"codes id", {0, 0, 0, 0, 0, 0, Id(StartCodesId::Count)}},
      {"codes id below -1", {0, 0, 0, 0, 0, 0, -2}},
  };
  for (const auto &c : cases) {
    const auto ok = Row(BufKind::LiveAudio, Role::In, Need::Any);
    std::vector<int32_t> packed(ok.begin(), ok.end());
    packed.insert(packed.end(), c.row.begin(), c.row.end());
    BufSpec specs[2];
    const SoError err = DecodeSpecs(packed.data(), packed.size(), 2, specs);
    EXPECT_EQ(err.fail, BufFail::Internal) << c.name;
    EXPECT_STREQ(err.code, "PIPELINE_FAILED") << c.name;
    EXPECT_EQ(err.specIndex, 1) << c.name;
  }
}

TEST(LiveStartWireDecode, RejectsALengthThatDoesNotMatchTheIds) {
  const auto packed = Pack({Row(BufKind::LiveAudio, Role::In, Need::Any)});
  BufSpec specs[2];
  EXPECT_STREQ(DecodeSpecs(packed.data(), packed.size(), 2, specs).code, "PIPELINE_FAILED");
  EXPECT_STREQ(DecodeSpecs(packed.data(), packed.size() - 1, 1, specs).code, "PIPELINE_FAILED");
  EXPECT_STREQ(DecodeSpecs(nullptr, 0, StartLease::kMaxSpecs + 1, specs).code, "PIPELINE_FAILED");
  EXPECT_FALSE(DecodeSpecs(nullptr, 0, 0, specs));
}

// ---------------------------------------------------------------------------------------------
// Acquire with the cursor starters' tables
// ---------------------------------------------------------------------------------------------

TEST_F(LiveStartWireFixture, AcquireReturnsCursorAndRateAndLeavesTheCursorWithTheLease) {
  const std::string in = LiveAudio(16000);
  const std::string out = LiveText();
  const auto packed = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording, 0, 0, 0,
          Id(StartCodesId::SttOnlineTextOut)),
  });
  const std::string ids[] = {in, out};
  int32_t result[2 * kResultStride] = {};
  auto live = pa_get_live_entry(in);
  ASSERT_NE(live, nullptr);
  {
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::SttOnline), packed.data(), packed.size(), ids, 2, &lease,
                         result));
    EXPECT_GE(result[0], 0);
    EXPECT_EQ(result[1], 16000);
    EXPECT_EQ(result[2], -1);
    EXPECT_EQ(result[3], 0);
    EXPECT_EQ(live->activeCursorCount(), 1);
  }
  // Nobody claimed the cursor: the lease released it, so a move goes through.
  EXPECT_EQ(live->activeCursorCount(), 0);
  Finish(in);
  std::string code;
  EXPECT_TRUE(Move(in, &code)) << code;
}

TEST_F(LiveStartWireFixture, AClaimedCursorOutlivesTheLease) {
  const std::string in = LiveAudio(16000);
  const auto packed = Pack({Row(BufKind::LiveAudio, Role::In, Need::Recording, 0, 0, kFlagCursor)});
  int32_t result[kResultStride] = {};
  auto live = pa_get_live_entry(in);
  int claimed = -1;
  {
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::Vad), packed.data(), packed.size(), &in, 1, &lease, result));
    claimed = lease.claimCursor(0);
    EXPECT_EQ(claimed, result[0]);
  }
  EXPECT_EQ(live->activeCursorCount(), 1);
  Finish(in);
  std::string code;
  EXPECT_FALSE(Move(in, &code));
  EXPECT_EQ(code, "AUDIO_TRANSFER_CURSORS_ACTIVE");
  live->releaseCursor(claimed);
  EXPECT_TRUE(Move(in, &code)) << code;
}

TEST_F(LiveStartWireFixture, PerRoleCodesKeepTodaysStrings) {
  const std::string in = LiveAudio(16000);
  const auto stt = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording, 0, 0, 0,
          Id(StartCodesId::SttOnlineTextOut)),
  });
  int32_t result[2 * kResultStride] = {};
  struct Case {
    StartCodesId table;
    std::string inId;
    std::string outId;
    const char *code;
  };
  const Case cases[] = {
      {StartCodesId::SttOnline, "live_missing", "txt_live_missing",
       "STT_PIPELINE_AUDIO_BUFFER_NOT_FOUND"},
      {StartCodesId::SttOnline, in, "txt_live_missing", "STT_PIPELINE_TEXT_BUFFER_NOT_FOUND"},
  };
  for (const auto &c : cases) {
    const std::string ids[] = {c.inId, c.outId};
    StartLease lease;
    const SoError err =
        Acquire(Id(c.table), stt.data(), stt.size(), ids, 2, &lease, result);
    EXPECT_STREQ(err.code, c.code) << c.inId << " / " << c.outId;
    EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
  }
  // KWS: the text out role has its own not-found code, like STT.
  const auto kws = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording, 0, 0, 0, Id(StartCodesId::KwsTextOut)),
  });
  const std::string ids[] = {in, "txt_live_missing"};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::Kws), kws.data(), kws.size(), ids, 2, &lease, result).code,
               "KWS_PIPELINE_TEXT_BUFFER_NOT_FOUND");
}

TEST_F(LiveStartWireFixture, RateStateAndMovedUseTheTable) {
  const std::string wrongRate = LiveAudio(8000);
  const std::string out = LiveText();
  const auto stt = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording, 0, 0, 0,
          Id(StartCodesId::SttOnlineTextOut)),
  });
  int32_t result[2 * kResultStride] = {};
  {
    const std::string ids[] = {wrongRate, out};
    StartLease lease;
    const SoError err = Acquire(Id(StartCodesId::SttOnline), stt.data(), stt.size(), ids, 2,
                                &lease, result);
    EXPECT_STREQ(err.code, "STT_PIPELINE_SAMPLE_RATE_MISMATCH");
    EXPECT_EQ(pa_get_live_entry(wrongRate)->activeCursorCount(), 0);
  }
  const std::string finished = LiveAudio(16000);
  Finish(finished);
  {
    const std::string ids[] = {finished, out};
    StartLease lease;
    EXPECT_STREQ(Acquire(Id(StartCodesId::SttOnline), stt.data(), stt.size(), ids, 2, &lease,
                         result)
                     .code,
                 "STT_PIPELINE_BUFFER_NOT_RECORDING");
  }
  std::string code;
  ASSERT_TRUE(Move(finished, &code)) << code;
  {
    const std::string ids[] = {finished, out};
    StartLease lease;
    const SoError err = Acquire(Id(StartCodesId::SttOnline), stt.data(), stt.size(), ids, 2,
                                &lease, result);
    EXPECT_STREQ(err.code, "AUDIO_BUFFER_INVALIDATED");
    EXPECT_EQ(err.message, "Input live audio buffer " + finished +
                               " was moved into an offline buffer and is no longer valid");
  }
  // Enhancement online reports a rate mismatch with its own code on both platforms.
  const auto enh = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveAudio, Role::Out, Need::Recording),
  });
  const std::string audioOut = LiveAudio(16000);
  const std::string ids[] = {wrongRate, audioOut};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::EnhancementOnline), enh.data(), enh.size(), ids, 2, &lease,
                       result)
                   .code,
               "ENHANCEMENT_PIPELINE_SAMPLE_RATE_MISMATCH");
}

TEST_F(LiveStartWireFixture, SegmentAndTextCursorStarters) {
  const std::string in = LiveAudio(16000);
  const std::string seg = LiveSeg();
  int32_t result[2 * kResultStride] = {};
  const auto vad = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 0, 0, kFlagCursor),
      Row(BufKind::LiveSeg, Role::Out, Need::Recording),
  });
  {
    const std::string ids[] = {in, "seg_live_missing"};
    StartLease lease;
    EXPECT_STREQ(Acquire(Id(StartCodesId::Vad), vad.data(), vad.size(), ids, 2, &lease, result).code,
                 "VAD_BUFFER_NOT_FOUND");
  }
  {
    const std::string ids[] = {in, seg};
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::Diarization), vad.data(), vad.size(), ids, 2, &lease,
                         result));
    EXPECT_GE(result[0], 0);
  }
  // Punctuation online: a missing text buffer is a kind mismatch today, a finalized one an
  // invalid state; the input gets a segment cursor.
  const std::string tin = LiveText();
  const std::string tout = LiveText();
  const auto punct = Pack({
      Row(BufKind::LiveText, Role::In, Need::Recording, 0, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording),
  });
  {
    const std::string ids[] = {tin, "txt_live_missing"};
    StartLease lease;
    EXPECT_STREQ(Acquire(Id(StartCodesId::PunctuationOnline), punct.data(), punct.size(), ids, 2,
                         &lease, result)
                     .code,
                 "TEXT_BUFFER_KIND_MISMATCH");
  }
  {
    const std::string ids[] = {tin, tout};
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::PunctuationOnline), punct.data(), punct.size(), ids, 2,
                         &lease, result));
    EXPECT_GE(result[0], 0);
    EXPECT_EQ(result[1], 0);
  }
  std::string err;
  ASSERT_TRUE(txt_finalize_live(tout, &err)) << err;
  const std::string ids[] = {tin, tout};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::PunctuationOnline), punct.data(), punct.size(), ids, 2,
                       &lease, result)
                   .code,
               "TEXT_INVALID_STATE");
}

TEST_F(LiveStartWireFixture, AnUnknownStartTableIsAnInternalError) {
  const std::string in = LiveAudio(16000);
  const auto packed = Pack({Row(BufKind::LiveAudio, Role::In, Need::Recording, 0, 0, kFlagCursor)});
  int32_t result[kResultStride] = {};
  StartLease lease;
  const SoError err =
      Acquire(Id(StartCodesId::Count), packed.data(), packed.size(), &in, 1, &lease, result);
  EXPECT_EQ(err.fail, BufFail::Internal);
  EXPECT_STREQ(err.code, "PIPELINE_FAILED");
  EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
}
