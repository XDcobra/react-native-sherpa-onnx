/**
 * The packed start of the Android bridge (common/LiveStartWire.h): row decoding, its malformed
 * rows, and Acquire with the module tables of the starters (one code per condition, the
 * moved code, the rate check, the cursors handed out and the ones left behind).
 */
#include "AudioRegistry.h"
#include "LiveStartWire.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <array>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <limits>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace sherpaonnx::buf;
using namespace so_live_start;

namespace {

constexpr int64_t K(BufKind k) { return static_cast<int64_t>(k); }
constexpr int64_t R(Role r) { return static_cast<int64_t>(r); }
constexpr int64_t N(Need n) { return static_cast<int64_t>(n); }
constexpr int64_t Id(StartCodesId id) { return static_cast<int64_t>(id); }

/** One packed row (LiveStartWire.h column order). */
std::array<int64_t, kSpecStride> Row(BufKind kind, Role role, Need need, int64_t rate = 0,
                                     int64_t channels = 0, int64_t flags = 0,
                                     double startUs = -1.0, int64_t rateOf = -1) {
  int64_t start = 0;
  std::memcpy(&start, &startUs, sizeof start);
  return {K(kind), R(role), N(need), rate, channels, flags, rateOf, start};
}

std::vector<int64_t> Pack(std::initializer_list<std::array<int64_t, kSpecStride>> rows) {
  std::vector<int64_t> out;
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
      Row(BufKind::LiveText, Role::Out, Need::Any, 0, 0, kFlagOptional),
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
  EXPECT_EQ(specs[1].kind, BufKind::LiveText);
  EXPECT_EQ(specs[1].role, Role::Out);
  EXPECT_EQ(specs[1].need, Need::Any);
  EXPECT_FALSE(specs[1].openCursor);
  EXPECT_TRUE(specs[1].optional);
}

TEST(LiveStartWireDecode, DecodesAcceptOfflineAndTheExactStartTime) {
  const auto packed = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Any, 0, 1,
          kFlagCursor | kFlagPin | kFlagAcceptOffline, 62.5),
      Row(BufKind::LiveAudio, Role::In, Need::Any),
      Row(BufKind::LiveAudio, Role::In, Need::Any, 0, 0, 0, std::nan("")),
  });
  BufSpec specs[3];
  ASSERT_FALSE(DecodeSpecs(packed.data(), packed.size(), 3, specs));
  EXPECT_TRUE(specs[0].acceptOffline);
  EXPECT_TRUE(specs[0].openCursor);
  EXPECT_EQ(specs[0].startUs, 62.5);
  EXPECT_FALSE(specs[1].acceptOffline);
  EXPECT_EQ(specs[1].startUs, -1.0);
  EXPECT_EQ(NoStartBits(), packed[kSpecStride + kColStartUs]);
  EXPECT_TRUE(std::isnan(specs[2].startUs));
}

TEST(LiveStartWireDecode, RejectsMalformedRows) {
  struct Case {
    const char *name;
    std::array<int64_t, kSpecStride> row;
  };
  const Case cases[] = {
      {"kind below range", {-1, 0, 0, 0, 0, 0, -1, 0}},
      {"kind Invalid", {K(BufKind::Invalid), 0, 0, 0, 0, 0, -1, 0}},
      {"role", {0, 3, 0, 0, 0, 0, -1, 0}},
      {"need", {0, 0, 3, 0, 0, 0, -1, 0}},
      {"flags", {0, 0, 0, 0, 0, 16, -1, 0}},
      {"rate", {0, 0, 0, -1, 0, 0, -1, 0}},
      {"rate above int", {0, 0, 0, int64_t{1} << 40, 0, 0, -1, 0}},
      {"channels", {0, 0, 0, 0, -2, 0, -1, 0}},
      {"rate-of below -1", {0, 0, 0, 0, 0, 0, -2, 0}},
      {"rate-of not before its row", {0, 0, 0, 0, 0, 0, 1, 0}},
  };
  for (const auto &c : cases) {
    const auto ok = Row(BufKind::LiveAudio, Role::In, Need::Any);
    std::vector<int64_t> packed(ok.begin(), ok.end());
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
// Acquire with the module tables
// ---------------------------------------------------------------------------------------------

TEST_F(LiveStartWireFixture, AcquireReturnsCursorAndRateAndLeavesTheCursorWithTheLease) {
  const std::string in = LiveAudio(16000);
  const std::string out = LiveText();
  const auto packed = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording),
  });
  const std::string ids[] = {in, out};
  int64_t result[2 * kResultStride] = {};
  auto live = pa_get_live_entry(in);
  ASSERT_NE(live, nullptr);
  {
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::Stt), packed.data(), packed.size(), ids, 2, &lease,
                         result));
    EXPECT_GE(result[kResCursor], 0);
    EXPECT_EQ(result[kResSampleRate], 16000);
    EXPECT_EQ(result[kResKind], K(BufKind::LiveAudio));
    EXPECT_EQ(result[kResPin], 0);
    EXPECT_EQ(result[kResStartSample], -1);
    EXPECT_EQ(result[kResultStride + kResCursor], -1);
    EXPECT_EQ(result[kResultStride + kResSampleRate], 0);
    EXPECT_EQ(result[kResultStride + kResKind], K(BufKind::LiveText));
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
  int64_t result[kResultStride] = {};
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

TEST_F(LiveStartWireFixture, EveryRoleAnswersTheModuleCodeAndNamesItself) {
  const std::string in = LiveAudio(16000);
  const auto stt = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording),
  });
  int64_t result[2 * kResultStride] = {};
  struct Case {
    StartCodesId table;
    std::string inId;
    std::string outId;
    const char *code;
    const char *role;
    const char *kind;
  };
  const Case cases[] = {
      {StartCodesId::Stt, "live_missing", "txt_live_missing", "STT_BUFFER_NOT_FOUND", "input",
       "liveAudio"},
      {StartCodesId::Stt, in, "txt_live_missing", "STT_BUFFER_NOT_FOUND", "output", "liveText"},
      {StartCodesId::Kws, in, "txt_live_missing", "KWS_BUFFER_NOT_FOUND", "output", "liveText"},
      // An id of another kind: the text out role names a live audio buffer; bufferKind is the
      // kind the buffer is, not the one the role asked for.
      {StartCodesId::Kws, in, in, "KWS_BUFFER_KIND_MISMATCH", "output", "liveAudio"},
  };
  for (const auto &c : cases) {
    const std::string ids[] = {c.inId, c.outId};
    StartLease lease;
    const SoError err =
        Acquire(Id(c.table), stt.data(), stt.size(), ids, 2, &lease, result);
    EXPECT_STREQ(err.code, c.code) << c.inId << " / " << c.outId;
    EXPECT_STREQ(err.bufferRole, c.role) << c.inId << " / " << c.outId;
    EXPECT_STREQ(err.bufferKind, c.kind) << c.inId << " / " << c.outId;
    EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
  }
}

TEST_F(LiveStartWireFixture, RateStateAndMovedUseTheTable) {
  const std::string wrongRate = LiveAudio(8000);
  const std::string out = LiveText();
  const auto stt = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording),
  });
  int64_t result[2 * kResultStride] = {};
  {
    const std::string ids[] = {wrongRate, out};
    StartLease lease;
    const SoError err = Acquire(Id(StartCodesId::Stt), stt.data(), stt.size(), ids, 2,
                                &lease, result);
    EXPECT_STREQ(err.code, "STT_SAMPLE_RATE_MISMATCH");
    EXPECT_EQ(pa_get_live_entry(wrongRate)->activeCursorCount(), 0);
  }
  const std::string finished = LiveAudio(16000);
  Finish(finished);
  {
    const std::string ids[] = {finished, out};
    StartLease lease;
    EXPECT_STREQ(Acquire(Id(StartCodesId::Stt), stt.data(), stt.size(), ids, 2, &lease,
                         result)
                     .code,
                 "STT_BUFFER_NOT_RECORDING");
  }
  std::string code;
  ASSERT_TRUE(Move(finished, &code)) << code;
  {
    const std::string ids[] = {finished, out};
    StartLease lease;
    const SoError err = Acquire(Id(StartCodesId::Stt), stt.data(), stt.size(), ids, 2,
                                &lease, result);
    EXPECT_STREQ(err.code, "AUDIO_BUFFER_INVALIDATED");
    EXPECT_EQ(err.message, "Input live audio buffer " + finished +
                               " was moved into an offline buffer and is no longer valid");
  }
  // Enhancement reports a rate mismatch with its module code.
  const auto enh = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording, 16000, 0, kFlagCursor),
      Row(BufKind::LiveAudio, Role::Out, Need::Recording),
  });
  const std::string audioOut = LiveAudio(16000);
  const std::string ids[] = {wrongRate, audioOut};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::Enhancement), enh.data(), enh.size(), ids, 2, &lease,
                       result)
                   .code,
               "ENHANCEMENT_SAMPLE_RATE_MISMATCH");
}

TEST_F(LiveStartWireFixture, SegmentAndTextCursorStarters) {
  const std::string in = LiveAudio(16000);
  const std::string seg = LiveSeg();
  int64_t result[2 * kResultStride] = {};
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
  // Punctuation online: the module's not-found and not-recording codes; the input gets a
  // segment cursor.
  const std::string tin = LiveText();
  const std::string tout = LiveText();
  const auto punct = Pack({
      Row(BufKind::LiveText, Role::In, Need::Recording, 0, 0, kFlagCursor),
      Row(BufKind::LiveText, Role::Out, Need::Recording),
  });
  {
    const std::string ids[] = {tin, "txt_live_missing"};
    StartLease lease;
    EXPECT_STREQ(Acquire(Id(StartCodesId::Punctuation), punct.data(), punct.size(), ids, 2,
                         &lease, result)
                     .code,
                 "PUNCTUATION_BUFFER_NOT_FOUND");
  }
  {
    const std::string ids[] = {tin, tout};
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::Punctuation), punct.data(), punct.size(), ids, 2,
                         &lease, result));
    EXPECT_GE(result[0], 0);
    EXPECT_EQ(result[1], 0);
  }
  std::string err;
  ASSERT_TRUE(txt_finalize_live(tout, &err)) << err;
  const std::string ids[] = {tin, tout};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::Punctuation), punct.data(), punct.size(), ids, 2,
                       &lease, result)
                   .code,
               "PUNCTUATION_BUFFER_NOT_RECORDING");
}

TEST_F(LiveStartWireFixture, AnUnknownStartTableIsAnInternalError) {
  const std::string in = LiveAudio(16000);
  const auto packed = Pack({Row(BufKind::LiveAudio, Role::In, Need::Recording, 0, 0, kFlagCursor)});
  int64_t result[kResultStride] = {};
  StartLease lease;
  const SoError err =
      Acquire(Id(StartCodesId::Count), packed.data(), packed.size(), &in, 1, &lease, result);
  EXPECT_EQ(err.fail, BufFail::Internal);
  EXPECT_STREQ(err.code, "PIPELINE_FAILED");
  EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
}

// ---------------------------------------------------------------------------------------------
// A live-or-offline role with a pin and a start position (the PCM player)
// ---------------------------------------------------------------------------------------------

namespace {

int g_pins = 0;
int64_t TestPin(const std::shared_ptr<PaLiveEntry> &entry) {
  ++g_pins;
  return reinterpret_cast<int64_t>(new std::shared_ptr<PaLiveEntry>(entry));
}
void TestUnpin(int64_t handle) {
  --g_pins;
  delete reinterpret_cast<std::shared_ptr<PaLiveEntry> *>(handle);
}

std::array<int64_t, kSpecStride> PcmRow(double startUs = -1.0) {
  return Row(BufKind::LiveAudio, Role::In, Need::Any, 0, 1,
             kFlagCursor | kFlagPin | kFlagAcceptOffline, startUs);
}

}  // namespace

TEST_F(LiveStartWireFixture, ALiveIdGetsCursorPinAndAClampedStart) {
  const std::string in = LiveAudio(16000);
  std::vector<float> chunk(16000);
  for (size_t i = 0; i < chunk.size(); ++i) chunk[i] = static_cast<float>(i) / 16000.0f;
  std::string code, msg;
  ASSERT_TRUE(pa_append_samples_to_live(in, chunk.data(), chunk.size(), 16000, &code, &msg));
  auto live = pa_get_live_entry(in);
  const auto packed = Pack({PcmRow(62.5)});
  int64_t result[kResultStride] = {};
  g_pins = 0;
  {
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &in, 1, &lease,
                         result, &TestPin, &TestUnpin));
    EXPECT_EQ(result[kResKind], K(BufKind::LiveAudio));
    EXPECT_GE(result[kResCursor], 0);
    EXPECT_NE(result[kResPin], 0);
    EXPECT_EQ(g_pins, 1);
    // 62.5 us at 16 kHz is exactly one sample: the double travels unrounded.
    EXPECT_EQ(result[kResStartSample], 1);
    lease.claimCursor(0);
  }
  EXPECT_EQ(live->activeCursorCount(), 1);
  std::vector<float> out(4);
  int copied = 0;
  ASSERT_TRUE(pa_drain_entry_cursor_into(live, static_cast<int>(result[kResCursor]), out.data(), 4,
                                         &copied, &code, &msg));
  EXPECT_EQ(copied, 4);
  // The cursor was moved to sample 1.
  EXPECT_FLOAT_EQ(out[0], chunk[1]);
  EXPECT_FLOAT_EQ(out[3], chunk[4]);
  live->releaseCursor(static_cast<int>(result[kResCursor]));
  TestUnpin(result[kResPin]);
  EXPECT_EQ(g_pins, 0);

  // Past the written end: clamped to it.
  {
    const auto far = Pack({PcmRow(10e6)});
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::PcmPlayer), far.data(), far.size(), &in, 1, &lease,
                         result, &TestPin, &TestUnpin));
    EXPECT_EQ(result[kResStartSample], 16000);
    TestUnpin(result[kResPin]);
  }

  // A time far beyond int64 samples never overflows the cast: it clamps like any later time.
  for (const double huge : {1e30, std::numeric_limits<double>::infinity()}) {
    const auto far = Pack({PcmRow(huge)});
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::PcmPlayer), far.data(), far.size(), &in, 1, &lease,
                         result, &TestPin, &TestUnpin));
    EXPECT_EQ(result[kResStartSample], 16000);
    TestUnpin(result[kResPin]);
  }
}

TEST_F(LiveStartWireFixture, AnOfflineIdBecomesOfflineAudioWithoutCursorOrPin) {
  const std::string in = LiveAudio(16000);
  Finish(in);
  std::string code;
  ASSERT_TRUE(Move(in, &code)) << code;
  const std::string off = audio_.back();
  const auto packed = Pack({PcmRow(1e6)});
  int64_t result[kResultStride] = {};
  g_pins = 0;
  StartLease lease;
  ASSERT_FALSE(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &off, 1, &lease,
                       result, &TestPin, &TestUnpin));
  EXPECT_EQ(result[kResKind], K(BufKind::OfflineAudio));
  EXPECT_EQ(result[kResCursor], -1);
  EXPECT_EQ(result[kResPin], 0);
  EXPECT_EQ(result[kResSampleRate], 16000);
  // Clamped to the 1600 samples it holds.
  EXPECT_EQ(result[kResStartSample], 1600);
  EXPECT_EQ(g_pins, 0);
  EXPECT_NE(lease.offlineAudio(0), nullptr);
}

TEST_F(LiveStartWireFixture, AMovedOrUnknownIdKeepsTheLiveCodes) {
  const std::string in = LiveAudio(16000);
  Finish(in);
  std::string code;
  ASSERT_TRUE(Move(in, &code)) << code;
  const auto packed = Pack({PcmRow()});
  int64_t result[kResultStride] = {};
  g_pins = 0;
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &in, 1, &lease,
                       result, &TestPin, &TestUnpin)
                   .code,
               "AUDIO_BUFFER_INVALIDATED");
  const std::string unknown = "live_never";
  EXPECT_STREQ(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &unknown, 1,
                       &lease, result, &TestPin, &TestUnpin)
                   .code,
               "PCM_PLAYER_BUFFER_NOT_FOUND");
  EXPECT_EQ(g_pins, 0);
}

TEST_F(LiveStartWireFixture, AFinishedLiveIdIsAcceptedAndAChannelMismatchIsRefused) {
  const std::string in = LiveAudio(16000);
  Finish(in);
  const auto packed = Pack({PcmRow()});
  int64_t result[kResultStride] = {};
  g_pins = 0;
  {
    StartLease lease;
    ASSERT_FALSE(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &in, 1,
                         &lease, result, &TestPin, &TestUnpin));
    TestUnpin(result[kResPin]);
  }
  // Live buffers are mono: a row that expects two channels shows the channel check's code.
  const std::string id = LiveAudio(16000);
  const auto stereo = Pack({Row(BufKind::LiveAudio, Role::In, Need::Any, 0, 2,
                                kFlagCursor | kFlagPin | kFlagAcceptOffline)});
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::PcmPlayer), stereo.data(), stereo.size(), &id, 1, &lease,
                       result, &TestPin, &TestUnpin)
                   .code,
               "PCM_PLAYER_CHANNEL_COUNT_MISMATCH");
  EXPECT_EQ(g_pins, 0);
  EXPECT_EQ(pa_get_live_entry(id)->activeCursorCount(), 0);
}

TEST_F(LiveStartWireFixture, APinWithoutAPinnerOrOnAnotherKindIsMalformed) {
  const std::string in = LiveAudio(16000);
  const std::string seg = LiveSeg();
  const auto packed = Pack({PcmRow()});
  int64_t result[kResultStride] = {};
  StartLease lease;
  EXPECT_STREQ(
      Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &in, 1, &lease, result)
          .code,
      "PIPELINE_FAILED");
  EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
  const auto segPin = Pack({Row(BufKind::LiveSeg, Role::In, Need::Any, 0, 0, kFlagPin)});
  EXPECT_STREQ(Acquire(Id(StartCodesId::PcmPlayer), segPin.data(), segPin.size(), &seg, 1, &lease,
                       result, &TestPin, &TestUnpin)
                   .code,
               "PIPELINE_FAILED");
}

namespace {
int64_t FailingPin(const std::shared_ptr<PaLiveEntry> &) { return 0; }
}  // namespace

TEST_F(LiveStartWireFixture, AFailedPinLeavesNoCursorBehind) {
  const std::string in = LiveAudio(16000);
  const auto packed = Pack({PcmRow()});
  int64_t result[kResultStride] = {};
  StartLease lease;
  EXPECT_STREQ(Acquire(Id(StartCodesId::PcmPlayer), packed.data(), packed.size(), &in, 1, &lease,
                       result, &FailingPin, &TestUnpin)
                   .code,
               "PIPELINE_FAILED");
  EXPECT_EQ(pa_get_live_entry(in)->activeCursorCount(), 0);
}

TEST_F(LiveStartWireFixture, AStartPositionNeedsALiveCursorOrAnOfflineBuffer) {
  const std::string in = LiveAudio(16000);
  const auto packed =
      Pack({Row(BufKind::LiveAudio, Role::In, Need::Any, 0, 0, 0, 1000.0)});
  int64_t result[kResultStride] = {};
  StartLease lease;
  EXPECT_STREQ(
      Acquire(Id(StartCodesId::Vad), packed.data(), packed.size(), &in, 1, &lease, result).code,
      "PIPELINE_FAILED");
  const auto text = Pack({Row(BufKind::LiveText, Role::In, Need::Any, 0, 0, kFlagAcceptOffline)});
  const std::string tin = LiveText();
  EXPECT_STREQ(
      Acquire(Id(StartCodesId::Vad), text.data(), text.size(), &tin, 1, &lease, result).code,
      "PIPELINE_FAILED");
}

TEST_F(LiveStartWireFixture, AnOutputFollowsTheRateOfItsInput) {
  const std::string in = LiveAudio(16000);
  const std::string seg = LiveSeg();
  const std::string same = LiveAudio(16000);
  const std::string other = LiveAudio(48000);
  // Separation-like: audio in, segment in, audio out at the input's rate (rate-of 0).
  const auto packed = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording),
      Row(BufKind::LiveSeg, Role::In, Need::Any),
      Row(BufKind::LiveAudio, Role::Out, Need::Recording, 0, 0, 0, -1.0, 0),
  });
  BufSpec specs[3];
  ASSERT_FALSE(DecodeSpecs(packed.data(), packed.size(), 3, specs));
  EXPECT_EQ(specs[0].rateOf, -1);
  EXPECT_EQ(specs[2].rateOf, 0);
  int64_t result[3 * kResultStride] = {};
  {
    const std::string ids[] = {in, seg, same};
    StartLease lease;
    EXPECT_FALSE(Acquire(Id(StartCodesId::Separation), packed.data(), packed.size(), ids, 3, &lease,
                         result));
  }
  {
    const std::string ids[] = {in, seg, other};
    StartLease lease;
    const SoError err = Acquire(Id(StartCodesId::Separation), packed.data(), packed.size(), ids, 3,
                                &lease, result);
    EXPECT_STREQ(err.code, "SEPARATION_SAMPLE_RATE_MISMATCH");
    EXPECT_STREQ(err.bufferRole, "output");
    EXPECT_EQ(err.message, "Output live audio buffer " + other +
                               " has sample rate 48000 Hz, expected 16000 Hz");
  }
  // A rate-of that names the segment buffer is a malformed start.
  const auto bad = Pack({
      Row(BufKind::LiveAudio, Role::In, Need::Recording),
      Row(BufKind::LiveSeg, Role::In, Need::Any),
      Row(BufKind::LiveAudio, Role::Out, Need::Recording, 0, 0, 0, -1.0, 1),
  });
  const std::string ids[] = {in, seg, same};
  StartLease lease;
  EXPECT_STREQ(
      Acquire(Id(StartCodesId::Separation), bad.data(), bad.size(), ids, 3, &lease, result).code,
      "PIPELINE_FAILED");
}
