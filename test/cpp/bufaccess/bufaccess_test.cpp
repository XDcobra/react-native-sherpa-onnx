/**
 * Shared buffer access (common/BufAccess.h): the checks per buffer kind, the code tables, the
 * start lease and buf_acquire_start's precedence. Concurrency is in
 * bufaccess_concurrency_test.cpp.
 */
#include "AudioRegistry.h"
#include "BufAccess.h"
#include "LiveStartCodes.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <string>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;
using namespace sherpaonnx::buf;

namespace {

class BufAccessFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("bufaccess_" + std::to_string(::getpid()));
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

  std::string LiveAudio(int rate = 16000, int channels = 1) {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(rate, channels, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg))
        << msg;
    audio_.push_back(id);
    return id;
  }
  std::string OfflineAudio(int rate = 16000) {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_empty_offline(rate, 1, &id, &code, &msg)) << msg;
    audio_.push_back(id);
    return id;
  }
  std::string LiveText() {
    std::string id, err;
    EXPECT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    text_.push_back(id);
    return id;
  }
  std::string OfflineText(bool populated) {
    std::string id, err;
    if (populated) {
      EXPECT_TRUE(txt_create_offline_from_text("hello", "en", "", "", &id, &err)) << err;
    } else {
      EXPECT_TRUE(txt_create_empty_offline(&id, &err)) << err;
    }
    text_.push_back(id);
    return id;
  }
  std::string LiveSeg() {
    std::string id, err;
    EXPECT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
    seg_.push_back(id);
    return id;
  }
  std::string OfflineSeg() {
    std::string id, err;
    EXPECT_TRUE(seg_create_empty_offline("", &id, &err)) << err;
    seg_.push_back(id);
    return id;
  }
  // A finished live audio id moved into an offline buffer; returns the live id.
  std::string MovedLive(std::string *offlineOut = nullptr) {
    const std::string id = LiveAudio();
    std::vector<float> chunk(1600, 0.25f);
    std::string code, msg, off;
    EXPECT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), 16000, &code, &msg));
    EXPECT_TRUE(pa_finalize_live(id, &code, &msg));
    EXPECT_TRUE(pa_move_live_to_offline_resampled(id, 0, &off, &code, &msg)) << code << msg;
    audio_.push_back(off);
    if (offlineOut) *offlineOut = off;
    return id;
  }

  fs::path dir_;
  std::vector<std::string> audio_, text_, seg_;
};

constexpr StartCodes kTestCodes = SO_START_CODES("TESTMOD");

}  // namespace

// ---------------------------------------------------------------------------------------------
// Live audio
// ---------------------------------------------------------------------------------------------

TEST_F(BufAccessFixture, LiveAudioResolvesAndChecksStateRateChannels) {
  const std::string id = LiveAudio(16000, 1);
  std::shared_ptr<PaLiveEntry> e;
  EXPECT_EQ(buf_check_live_audio(id, Need::Recording, {16000, 1}, &e), BufFail::None);
  ASSERT_NE(e, nullptr);
  EXPECT_EQ(e->bufferId, id);
  EXPECT_EQ(buf_check_live_audio(id, Need::Any, {}, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_live_audio(id, Need::Finished, {}, nullptr), BufFail::NotRecording);
  EXPECT_EQ(buf_check_live_audio(id, Need::Any, {48000, 0}, nullptr), BufFail::SampleRateMismatch);
  EXPECT_EQ(buf_check_live_audio(id, Need::Any, {0, 2}, nullptr), BufFail::ChannelCountMismatch);

  std::string code, msg;
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  e.reset();
  EXPECT_EQ(buf_check_live_audio(id, Need::Recording, {}, &e), BufFail::NotRecording);
  EXPECT_NE(e, nullptr) << "a resolved entry is handed out also when a later check failed";
  EXPECT_EQ(buf_check_live_audio(id, Need::Any, {}, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_live_audio(id, Need::Finished, {}, nullptr), BufFail::None);
}

TEST_F(BufAccessFixture, LiveAudioUnknownReleasedMovedAndOtherKind) {
  EXPECT_EQ(buf_check_live_audio("live_nope", Need::Any, {}, nullptr), BufFail::NotFound);
  EXPECT_EQ(buf_check_live_audio("", Need::Any, {}, nullptr), BufFail::NotFound);

  const std::string released = LiveAudio();
  ASSERT_TRUE(pa_release_buffer(released));
  EXPECT_EQ(buf_check_live_audio(released, Need::Any, {}, nullptr), BufFail::NotFound);

  std::string off;
  const std::string moved = MovedLive(&off);
  EXPECT_EQ(buf_check_live_audio(moved, Need::Any, {}, nullptr), BufFail::Moved);
  // Releasing the moved live id or the offline it became keeps it reported as moved.
  pa_release_buffer(moved);
  EXPECT_EQ(buf_check_live_audio(moved, Need::Any, {}, nullptr), BufFail::Moved);
  pa_release_buffer(off);
  EXPECT_EQ(buf_check_live_audio(moved, Need::Any, {}, nullptr), BufFail::Moved);

  EXPECT_EQ(buf_check_live_audio(OfflineAudio(), Need::Any, {}, nullptr), BufFail::KindMismatch);
  EXPECT_EQ(buf_check_live_audio(LiveText(), Need::Any, {}, nullptr), BufFail::KindMismatch);
  EXPECT_EQ(buf_check_live_audio(OfflineSeg(), Need::Any, {}, nullptr), BufFail::KindMismatch);
}

TEST_F(BufAccessFixture, ClassifyLiveIsLookupAndMovedInOneCall) {
  const std::string id = LiveAudio();
  std::shared_ptr<PaLiveEntry> e;
  EXPECT_EQ(pa_classify_live(id, &e), BufFail::None);
  EXPECT_NE(e, nullptr);
  EXPECT_EQ(pa_classify_live(MovedLive(), nullptr), BufFail::Moved);
  EXPECT_EQ(pa_classify_live(OfflineAudio(), nullptr), BufFail::NotFound)
      << "kind is buf_check_live_audio's job";
}

TEST_F(BufAccessFixture, GenericAudioApiReportsTheSharedMovedMessage) {
  const std::string moved = MovedLive();
  std::vector<float> chunk(160, 0.f);
  std::string code, msg;
  EXPECT_FALSE(pa_append_samples_to_live(moved, chunk.data(), chunk.size(), 16000, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  EXPECT_EQ(msg, "Live audio buffer " + moved +
                     " was moved into an offline buffer and is no longer valid");
  code.clear();
  msg.clear();
  EXPECT_FALSE(pa_finalize_live("live_nope", &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_NOT_FOUND");
  EXPECT_EQ(msg, "Live buffer not found");
  std::string off;
  code.clear();
  EXPECT_FALSE(pa_move_live_to_offline_resampled(moved, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
}

// ---------------------------------------------------------------------------------------------
// Offline audio, text, segments
// ---------------------------------------------------------------------------------------------

TEST_F(BufAccessFixture, OfflineAudioChecksKindAndFormat) {
  const std::string id = OfflineAudio(22050);
  std::shared_ptr<PaOfflineEntry> e;
  EXPECT_EQ(buf_check_offline_audio(id, {}, &e), BufFail::None);
  EXPECT_NE(e, nullptr);
  EXPECT_EQ(buf_check_offline_audio(id, {16000, 0}, nullptr), BufFail::SampleRateMismatch);
  EXPECT_EQ(buf_check_offline_audio(id, {0, 2}, nullptr), BufFail::ChannelCountMismatch);
  EXPECT_EQ(buf_check_offline_audio("off_nope", {}, nullptr), BufFail::NotFound);
  EXPECT_EQ(buf_check_offline_audio(LiveAudio(), {}, nullptr), BufFail::KindMismatch);
}

TEST_F(BufAccessFixture, LiveTextChecksStateAndKind) {
  const std::string id = LiveText();
  std::shared_ptr<TxtLiveEntry> e;
  EXPECT_EQ(buf_check_live_text(id, Need::Recording, &e), BufFail::None);
  EXPECT_NE(e, nullptr);
  std::string err;
  ASSERT_TRUE(txt_finalize_live(id, &err)) << err;
  EXPECT_EQ(buf_check_live_text(id, Need::Recording, nullptr), BufFail::NotRecording);
  EXPECT_EQ(buf_check_live_text(id, Need::Any, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_live_text(id, Need::Finished, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_live_text("txt_nope", Need::Any, nullptr), BufFail::NotFound);
  EXPECT_EQ(buf_check_live_text(OfflineText(true), Need::Any, nullptr), BufFail::KindMismatch);
  EXPECT_EQ(buf_check_live_text(LiveAudio(), Need::Any, nullptr), BufFail::KindMismatch);
  const std::string released = LiveText();
  txt_release_buffer(released);
  EXPECT_EQ(buf_check_live_text(released, Need::Any, nullptr), BufFail::NotFound);
}

TEST_F(BufAccessFixture, OfflineTextChecksPopulatedState) {
  const std::string empty = OfflineText(false);
  const std::string full = OfflineText(true);
  std::shared_ptr<TxtOfflineEntry> e;
  EXPECT_EQ(buf_check_offline_text(empty, false, false, &e), BufFail::None);
  EXPECT_NE(e, nullptr);
  EXPECT_EQ(buf_check_offline_text(empty, false, true, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_offline_text(empty, true, false, nullptr), BufFail::NotRecording);
  EXPECT_EQ(buf_check_offline_text(full, true, false, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_offline_text(full, false, true, nullptr), BufFail::NotRecording);
  EXPECT_EQ(buf_check_offline_text("txt_off_nope", false, false, nullptr), BufFail::NotFound);
  EXPECT_EQ(buf_check_offline_text(LiveText(), false, false, nullptr), BufFail::KindMismatch);
}

TEST_F(BufAccessFixture, SegmentsCheckStateAndKind) {
  const std::string live = LiveSeg();
  std::shared_ptr<SegLiveEntry> e;
  EXPECT_EQ(buf_check_live_seg(live, Need::Recording, &e), BufFail::None);
  EXPECT_NE(e, nullptr);
  std::string err;
  ASSERT_TRUE(seg_finalize_live(live, &err)) << err;
  EXPECT_EQ(buf_check_live_seg(live, Need::Recording, nullptr), BufFail::NotRecording);
  EXPECT_EQ(buf_check_live_seg(live, Need::Finished, nullptr), BufFail::None);
  EXPECT_EQ(buf_check_live_seg("seg_nope", Need::Any, nullptr), BufFail::NotFound);

  const std::string off = OfflineSeg();
  std::shared_ptr<SegOfflineEntry> o;
  EXPECT_EQ(buf_check_offline_seg(off, &o), BufFail::None);
  EXPECT_NE(o, nullptr);
  EXPECT_EQ(buf_check_live_seg(off, Need::Any, nullptr), BufFail::KindMismatch);
  EXPECT_EQ(buf_check_offline_seg(live, nullptr), BufFail::KindMismatch);
  EXPECT_EQ(buf_check_offline_seg("seg_off_nope", nullptr), BufFail::NotFound);
}

// ---------------------------------------------------------------------------------------------
// Cursors
// ---------------------------------------------------------------------------------------------

TEST_F(BufAccessFixture, OpenLiveCursorChecksThenOpens) {
  const std::string id = LiveAudio();
  std::shared_ptr<PaLiveEntry> e;
  int cursor = -7;
  ASSERT_EQ(pa_open_live_cursor(id, Need::Recording, {16000, 1}, &e, &cursor), BufFail::None);
  ASSERT_NE(e, nullptr);
  EXPECT_GE(cursor, 0);
  EXPECT_EQ(e->activeCursorCount(), 1);
  e->releaseCursor(cursor);

  EXPECT_EQ(pa_open_live_cursor(id, Need::Any, {8000, 0}, nullptr, &cursor),
            BufFail::SampleRateMismatch);
  EXPECT_EQ(cursor, -1);
  EXPECT_EQ(e->activeCursorCount(), 0) << "a failed check opens no cursor";
  EXPECT_EQ(pa_open_live_cursor(MovedLive(), Need::Any, {}, nullptr, &cursor), BufFail::Moved);
  EXPECT_EQ(pa_open_live_cursor("live_nope", Need::Any, {}, nullptr, &cursor), BufFail::NotFound);
  EXPECT_EQ(pa_open_live_cursor(OfflineAudio(), Need::Any, {}, nullptr, &cursor),
            BufFail::KindMismatch);
}

TEST_F(BufAccessFixture, OpenLiveCursorRefusesAnEntryWhoseIdWasReleased) {
  // A starter that resolved the entry before a release: the id no longer names it, the entry
  // stays alive (released_ false) through the holder, and no cursor may be made on it.
  const std::string id = LiveAudio();
  auto holder = pa_get_live_entry(id);
  ASSERT_TRUE(pa_release_buffer(id));
  ASSERT_FALSE(holder->released_);
  int cursor = 0;
  EXPECT_EQ(pa_open_live_cursor(id, Need::Any, {}, nullptr, &cursor), BufFail::NotFound);
  EXPECT_EQ(cursor, -1);
  EXPECT_EQ(holder->activeCursorCount(), 0);
}

TEST_F(BufAccessFixture, OpenTextCursorChecksThenOpens) {
  const std::string id = LiveText();
  std::shared_ptr<TxtLiveEntry> e;
  int cursor = -1;
  ASSERT_EQ(txt_open_live_cursor(id, Need::Recording, &e, &cursor), BufFail::None);
  EXPECT_GE(cursor, 0);
  ASSERT_NE(e, nullptr);
  e->releaseSegmentCursor(cursor);
  std::string err;
  ASSERT_TRUE(txt_finalize_live(id, &err));
  EXPECT_EQ(txt_open_live_cursor(id, Need::Recording, nullptr, &cursor), BufFail::NotRecording);
  EXPECT_EQ(cursor, -1);
  EXPECT_EQ(txt_open_live_cursor("txt_nope", Need::Any, nullptr, &cursor), BufFail::NotFound);
}

// ---------------------------------------------------------------------------------------------
// Code tables
// ---------------------------------------------------------------------------------------------

TEST(StartCodesTest, MacroBuildsTheModuleCodes) {
  EXPECT_STREQ(kTestCodes.notFound, "TESTMOD_BUFFER_NOT_FOUND");
  EXPECT_STREQ(kTestCodes.kindMismatch, "TESTMOD_BUFFER_KIND_MISMATCH");
  EXPECT_STREQ(kTestCodes.notRecording, "TESTMOD_BUFFER_NOT_RECORDING");
  EXPECT_STREQ(kTestCodes.sampleRate, "TESTMOD_SAMPLE_RATE_MISMATCH");
  EXPECT_STREQ(kTestCodes.channels, "TESTMOD_CHANNEL_COUNT_MISMATCH");
  static_assert(so_start_codes_complete(kTestCodes), "macro sets every field");
}

TEST(StartCodesTest, MovedIsAlwaysInvalidatedAndSpecErrorsArePipelineFailed) {
  EXPECT_EQ(so_start_code(kTestCodes, BufFail::None), nullptr);
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::NotFound), "TESTMOD_BUFFER_NOT_FOUND");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::Moved), "AUDIO_BUFFER_INVALIDATED");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::KindMismatch), "TESTMOD_BUFFER_KIND_MISMATCH");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::NotRecording), "TESTMOD_BUFFER_NOT_RECORDING");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::SampleRateMismatch),
               "TESTMOD_SAMPLE_RATE_MISMATCH");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::ChannelCountMismatch),
               "TESTMOD_CHANNEL_COUNT_MISMATCH");
  EXPECT_STREQ(so_start_code(kTestCodes, BufFail::Internal), "PIPELINE_FAILED");
}

TEST(StartCodesTest, ModuleTablesAreCompleteAndIndexable) {
  for (int i = 0; i < static_cast<int>(StartCodesId::Count); ++i) {
    const StartCodes *t = so_start_codes_for(i);
    ASSERT_NE(t, nullptr) << i;
    EXPECT_TRUE(so_start_codes_complete(*t)) << i;
    // One module per table: every code carries the same <MODULE>_ prefix.
    const std::string nf(t->notFound);
    const std::string module = nf.substr(0, nf.size() - std::string("_BUFFER_NOT_FOUND").size());
    EXPECT_EQ(nf, module + "_BUFFER_NOT_FOUND") << i;
    EXPECT_EQ(std::string(t->kindMismatch), module + "_BUFFER_KIND_MISMATCH") << i;
    EXPECT_EQ(std::string(t->notRecording), module + "_BUFFER_NOT_RECORDING") << i;
    EXPECT_EQ(std::string(t->sampleRate), module + "_SAMPLE_RATE_MISMATCH") << i;
    EXPECT_EQ(std::string(t->channels), module + "_CHANNEL_COUNT_MISMATCH") << i;
    EXPECT_EQ(module.find("_PIPELINE"), std::string::npos) << i;
  }
  EXPECT_EQ(so_start_codes_for(-1), nullptr);
  EXPECT_EQ(so_start_codes_for(static_cast<int>(StartCodesId::Count)), nullptr);
  EXPECT_STREQ(so_start_codes_for(StartCodesId::Stt).notFound, "STT_BUFFER_NOT_FOUND");
  EXPECT_STREQ(so_start_codes_for(StartCodesId::PcmPlayer).channels,
               "PCM_PLAYER_CHANNEL_COUNT_MISMATCH");
  EXPECT_STREQ(so_start_codes_for(StartCodesId::Segmentation).notFound,
               "SEGMENTATION_BUFFER_NOT_FOUND");
}

// ---------------------------------------------------------------------------------------------
// buf_acquire_start and the lease
// ---------------------------------------------------------------------------------------------

TEST_F(BufAccessFixture, AcquireHoldsEveryBufferAndTheRequestedCursors) {
  const std::string in = LiveAudio(16000);
  const std::string out = LiveText();
  const std::string seg = LiveSeg();
  const BufSpec specs[] = {
      {BufKind::LiveAudio, Role::In, Need::Recording, {16000, 1}, /*openCursor=*/true},
      {BufKind::LiveText, Role::Out, Need::Recording},
      {BufKind::LiveSeg, Role::Aux, Need::Any, {}, false, /*optional=*/true},
  };
  const std::string ids[] = {in, out, seg};
  StartLease lease;
  const SoError err = buf_acquire_start(kTestCodes, specs, ids, 3, &lease);
  ASSERT_FALSE(err) << err.code << " " << err.message;
  EXPECT_EQ(err.message, "");
  ASSERT_EQ(lease.size(), 3u);
  auto live = lease.liveAudio(0);
  ASSERT_NE(live, nullptr);
  EXPECT_GE(lease.cursor(0), 0);
  EXPECT_EQ(live->activeCursorCount(), 1);
  EXPECT_NE(lease.liveText(1), nullptr);
  EXPECT_EQ(lease.cursor(1), -1);
  EXPECT_NE(lease.liveSeg(2), nullptr);
  EXPECT_EQ(lease.liveAudio(1), nullptr) << "typed access checks the slot kind";

  lease.reset();
  EXPECT_EQ(live->activeCursorCount(), 0) << "an unclaimed cursor goes with the lease";
  EXPECT_EQ(lease.size(), 0u);
}

TEST_F(BufAccessFixture, ClaimedCursorStaysWithTheCaller) {
  const std::string in = LiveAudio();
  const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording, {}, true};
  std::shared_ptr<PaLiveEntry> live;
  int claimed = -1;
  {
    StartLease lease;
    ASSERT_FALSE(buf_acquire_start(kTestCodes, &spec, &in, 1, &lease));
    live = lease.liveAudio(0);
    claimed = lease.claimCursor(0);
    EXPECT_GE(claimed, 0);
    EXPECT_EQ(lease.cursor(0), -1);
  }
  EXPECT_EQ(live->activeCursorCount(), 1);
  live->releaseCursor(claimed);
}

TEST_F(BufAccessFixture, MovedLeaseOwnsTheCursorsOnce) {
  const std::string in = LiveAudio();
  const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Any, {}, true};
  StartLease a;
  ASSERT_FALSE(buf_acquire_start(kTestCodes, &spec, &in, 1, &a));
  auto live = a.liveAudio(0);
  StartLease b(std::move(a));
  EXPECT_EQ(a.size(), 0u);
  EXPECT_EQ(b.size(), 1u);
  a.reset();
  EXPECT_EQ(live->activeCursorCount(), 1) << "the moved-from lease releases nothing";
  StartLease c;
  c = std::move(b);
  b.reset();
  EXPECT_EQ(live->activeCursorCount(), 1);
  c.reset();
  EXPECT_EQ(live->activeCursorCount(), 0);
}

TEST_F(BufAccessFixture, FailedStartReleasesEarlierCursorsSoAMoveSucceeds) {
  const std::string in = LiveAudio();
  const BufSpec specs[] = {
      {BufKind::LiveAudio, Role::In, Need::Any, {}, true},
      {BufKind::LiveText, Role::Out, Need::Recording},
  };
  const std::string ids[] = {in, "txt_missing"};
  StartLease lease;
  const SoError err = buf_acquire_start(kTestCodes, specs, ids, 2, &lease);
  ASSERT_TRUE(err);
  EXPECT_EQ(err.fail, BufFail::NotFound);
  EXPECT_EQ(err.specIndex, 1);
  EXPECT_STREQ(err.code, "TESTMOD_BUFFER_NOT_FOUND");
  EXPECT_EQ(err.message, "Output live text buffer not found: txt_missing");
  EXPECT_EQ(lease.size(), 0u);

  std::vector<float> chunk(1600, 0.1f);
  std::string code, msg, off;
  ASSERT_TRUE(pa_append_samples_to_live(in, chunk.data(), chunk.size(), 16000, &code, &msg));
  ASSERT_TRUE(pa_finalize_live(in, &code, &msg));
  EXPECT_TRUE(pa_move_live_to_offline_resampled(in, 0, &off, &code, &msg)) << code << " " << msg;
  audio_.push_back(off);
}

TEST_F(BufAccessFixture, MoveIsRefusedWhileTheLeaseHoldsACursor) {
  const std::string in = LiveAudio();
  std::string code, msg, off;
  std::vector<float> chunk(1600, 0.1f);
  ASSERT_TRUE(pa_append_samples_to_live(in, chunk.data(), chunk.size(), 16000, &code, &msg));
  const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Any, {}, true};
  StartLease lease;
  ASSERT_FALSE(buf_acquire_start(kTestCodes, &spec, &in, 1, &lease));
  ASSERT_TRUE(pa_finalize_live(in, &code, &msg));
  EXPECT_FALSE(pa_move_live_to_offline_resampled(in, 0, &off, &code, &msg));
  EXPECT_EQ(code, "AUDIO_TRANSFER_CURSORS_ACTIVE");
  lease.reset();
  EXPECT_TRUE(pa_move_live_to_offline_resampled(in, 0, &off, &code, &msg)) << msg;
  audio_.push_back(off);
}

TEST_F(BufAccessFixture, PrecedenceIsSpecOrderThenNotFoundKindStateRateChannels) {
  const std::string finalized = LiveAudio(16000);
  std::string code, msg;
  ASSERT_TRUE(pa_finalize_live(finalized, &code, &msg));
  const std::string wrongRate = LiveAudio(8000);

  // The first failing spec wins, whatever comes after it.
  {
    const BufSpec specs[] = {
        {BufKind::LiveAudio, Role::In, Need::Recording, {16000, 0}},
        {BufKind::LiveAudio, Role::Out, Need::Recording, {16000, 0}},
    };
    const std::string ids[] = {wrongRate, "live_missing"};
    StartLease lease;
    const SoError err = buf_acquire_start(kTestCodes, specs, ids, 2, &lease);
    EXPECT_EQ(err.fail, BufFail::SampleRateMismatch);
    EXPECT_EQ(err.specIndex, 0);
    EXPECT_STREQ(err.code, "TESTMOD_SAMPLE_RATE_MISMATCH");
    EXPECT_EQ(err.message, "Input live audio buffer " + wrongRate +
                               " has sample rate 8000 Hz, expected 16000 Hz");
  }
  // Within one buffer: state before rate.
  {
    const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording, {8000, 0}};
    StartLease lease;
    const SoError err = buf_acquire_start(kTestCodes, &spec, &finalized, 1, &lease);
    EXPECT_EQ(err.fail, BufFail::NotRecording);
    EXPECT_STREQ(err.code, "TESTMOD_BUFFER_NOT_RECORDING");
    EXPECT_EQ(err.message, "Input live audio buffer " + finalized + " is not recording");
  }
  // Moved before anything else, with the shared message and the cross-module code.
  {
    const std::string moved = MovedLive();
    const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording, {8000, 2}, true};
    StartLease lease;
    const SoError err = buf_acquire_start(kTestCodes, &spec, &moved, 1, &lease);
    EXPECT_EQ(err.fail, BufFail::Moved);
    EXPECT_STREQ(err.code, "AUDIO_BUFFER_INVALIDATED");
    EXPECT_EQ(err.message, "Input live audio buffer " + moved +
                               " was moved into an offline buffer and is no longer valid");
  }
  // Kind.
  {
    const std::string offline = OfflineAudio();
    const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording};
    StartLease lease;
    const SoError err = buf_acquire_start(kTestCodes, &spec, &offline, 1, &lease);
    EXPECT_EQ(err.fail, BufFail::KindMismatch);
    EXPECT_STREQ(err.code, "TESTMOD_BUFFER_KIND_MISMATCH");
    EXPECT_EQ(err.message, "Input buffer " + offline + " is not a live audio buffer");
  }
  // Channels last (live buffers are mono, so ask for two).
  {
    const std::string mono = LiveAudio(16000, 1);
    const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording, {16000, 2}};
    StartLease lease;
    const SoError err = buf_acquire_start(kTestCodes, &spec, &mono, 1, &lease);
    EXPECT_EQ(err.fail, BufFail::ChannelCountMismatch);
    EXPECT_STREQ(err.code, "TESTMOD_CHANNEL_COUNT_MISMATCH");
    EXPECT_EQ(err.message, "Input live audio buffer " + mono + " has channel count 1, expected 2");
  }
}

TEST_F(BufAccessFixture, AFailureNamesTheBufferAndItsRole) {
  const std::string in = LiveAudio();
  const BufSpec specs[] = {
      {BufKind::LiveAudio, Role::In, Need::Recording},
      {BufKind::LiveText, Role::Out, Need::Recording},
  };
  const std::string ids[] = {in, "txt_missing"};
  StartLease lease;
  const SoError err = buf_acquire_start(so_start_codes_for(StartCodesId::Stt), specs, ids, 2,
                                        &lease);
  // One code per condition: the text output answers the module's not-found code too.
  EXPECT_STREQ(err.code, "STT_BUFFER_NOT_FOUND");
  EXPECT_EQ(err.specIndex, 1);
  EXPECT_EQ(err.bufferId, "txt_missing");
  EXPECT_STREQ(err.bufferRole, "output");
  EXPECT_STREQ(err.bufferKind, "liveText");
  EXPECT_EQ(err.message, "Output live text buffer not found: txt_missing");

  const std::string missing[] = {"live_missing", "txt_missing"};
  const SoError first = buf_acquire_start(so_start_codes_for(StartCodesId::Stt), specs, missing,
                                          2, &lease);
  EXPECT_STREQ(first.code, "STT_BUFFER_NOT_FOUND");
  EXPECT_STREQ(first.bufferRole, "input");
  EXPECT_STREQ(first.bufferKind, "liveAudio");
  EXPECT_EQ(first.bufferId, "live_missing");

  // A spec error names no buffer.
  const BufSpec bad{BufKind::OfflineSeg, Role::Aux, Need::Recording};
  const SoError spec = buf_acquire_start(kTestCodes, &bad, &in, 1, &lease);
  EXPECT_STREQ(spec.code, "PIPELINE_FAILED");
  EXPECT_EQ(spec.bufferRole, nullptr);
  EXPECT_TRUE(spec.bufferId.empty());

  // Success names none either.
  const SoError ok = buf_acquire_start(kTestCodes, specs, &in, 1, &lease);
  EXPECT_FALSE(ok);
  EXPECT_EQ(ok.bufferRole, nullptr);
}

TEST_F(BufAccessFixture, OptionalEmptyIdIsSkippedRequiredEmptyIdIsNotFound) {
  const BufSpec specs[] = {
      {BufKind::LiveSeg, Role::Aux, Need::Any, {}, false, /*optional=*/true},
      {BufKind::LiveSeg, Role::Aux, Need::Any},
  };
  const std::string ids[] = {"", ""};
  StartLease lease;
  EXPECT_FALSE(buf_acquire_start(kTestCodes, specs, ids, 1, &lease));
  EXPECT_EQ(lease.size(), 1u);
  EXPECT_FALSE(lease.has(0));
  const SoError err = buf_acquire_start(kTestCodes, specs, ids, 2, &lease);
  EXPECT_EQ(err.fail, BufFail::NotFound);
  EXPECT_EQ(err.specIndex, 1);
}

TEST_F(BufAccessFixture, OfflineTextNeedMapsToPopulatedState) {
  const std::string empty = OfflineText(false);
  const std::string full = OfflineText(true);
  const BufSpec wantsEmpty{BufKind::OfflineText, Role::Out, Need::Recording};
  const BufSpec wantsText{BufKind::OfflineText, Role::In, Need::Finished};
  StartLease lease;
  EXPECT_FALSE(buf_acquire_start(kTestCodes, &wantsEmpty, &empty, 1, &lease));
  EXPECT_FALSE(buf_acquire_start(kTestCodes, &wantsText, &full, 1, &lease));
  SoError err = buf_acquire_start(kTestCodes, &wantsEmpty, &full, 1, &lease);
  EXPECT_EQ(err.fail, BufFail::NotRecording);
  EXPECT_EQ(err.message, "Output offline text buffer " + full + " is already populated");
  err = buf_acquire_start(kTestCodes, &wantsText, &empty, 1, &lease);
  EXPECT_EQ(err.message, "Input offline text buffer " + empty + " is empty");
}

TEST_F(BufAccessFixture, MalformedSpecsAreInternal) {
  const std::string off = OfflineAudio();
  StartLease lease;
  const BufSpec cursorOnOffline{BufKind::OfflineAudio, Role::In, Need::Any, {}, true};
  SoError err = buf_acquire_start(kTestCodes, &cursorOnOffline, &off, 1, &lease);
  EXPECT_EQ(err.fail, BufFail::Internal);
  EXPECT_STREQ(err.code, "PIPELINE_FAILED");
  const BufSpec stateOnOffline{BufKind::OfflineAudio, Role::In, Need::Recording};
  err = buf_acquire_start(kTestCodes, &stateOnOffline, &off, 1, &lease);
  EXPECT_EQ(err.fail, BufFail::Internal);
  std::vector<BufSpec> many(StartLease::kMaxSpecs + 1, BufSpec{BufKind::OfflineAudio, Role::In});
  std::vector<std::string> ids(many.size(), off);
  err = buf_acquire_start(kTestCodes, many.data(), ids.data(), many.size(), &lease);
  EXPECT_EQ(err.fail, BufFail::Internal);
  EXPECT_FALSE(buf_acquire_start(kTestCodes, many.data(), ids.data(), StartLease::kMaxSpecs, &lease));
  EXPECT_EQ(lease.size(), StartLease::kMaxSpecs);
}

TEST_F(BufAccessFixture, SuccessLeavesTheErrorEmpty) {
  const std::string in = LiveAudio();
  const BufSpec spec{BufKind::LiveAudio, Role::In, Need::Recording, {16000, 1}, true};
  StartLease lease;
  const SoError err = buf_acquire_start(kTestCodes, &spec, &in, 1, &lease);
  EXPECT_FALSE(err);
  EXPECT_EQ(err.code, nullptr);
  EXPECT_EQ(err.fail, BufFail::None);
  EXPECT_TRUE(err.message.empty());
  EXPECT_EQ(err.specIndex, -1);
}

TEST(SoErrorTest, CodedErrorKeepsCodeOutOfWhat) {
  try {
    throw SoCodedError("TEXT_SPOOL_WRITE_FAILED", "disk full");
  } catch (const SoCodedError &e) {
    EXPECT_EQ(e.code(), "TEXT_SPOOL_WRITE_FAILED");
    EXPECT_STREQ(e.what(), "disk full");
    EXPECT_STREQ(e.message(), "disk full");
  }
  EXPECT_EQ(so_moved_message("Live audio buffer", "live_1"),
            "Live audio buffer live_1 was moved into an offline buffer and is no longer valid");
}
