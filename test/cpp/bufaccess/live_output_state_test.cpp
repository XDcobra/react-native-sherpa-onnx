/**
 * The live output of a running pipeline (common/LiveOutputState.h): a write into an output that
 * was released is refused (text and segment entries carry `unregistered_` like audio), and the
 * look after a refused write tells a gone output (the module's not-found code, the buffer named
 * with role `output`) from a finalized one (a normal end). Build with -DBUFACCESS_SANITIZE=thread
 * for the release races.
 */
#include "AudioRegistry.h"
#include "LiveOutputState.h"
#include "PaResample.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int kRate = 16000;

class LiveOutputFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    dir_ = fs::temp_directory_path() / ("live_output_" + std::to_string(::getpid()));
    fs::create_directories(dir_);
    pa_configure_cache_dir(dir_.string());
    pa_configure_threshold(1ULL * 1024ULL * 1024ULL * 1024ULL);
    txt_configure_cache_dir(dir_.string());
    seg_configure_cache_dir(dir_.string());
  }
  void TearDown() override {
    std::error_code ec;
    fs::remove_all(dir_, ec);
  }

  static std::string LiveAudio() {
    std::string id, code, msg;
    EXPECT_TRUE(pa_create_live(kRate, 1, 1.0, PaLiveSpoolOptions{}, false, 0, &id, &code, &msg));
    return id;
  }
  static std::string LiveText() {
    std::string id, err;
    EXPECT_TRUE(txt_create_live(1024, 100, false, 0, "off", "", true, 0, &id, &err)) << err;
    return id;
  }
  static std::string LiveSeg() {
    std::string id, err;
    EXPECT_TRUE(seg_create_live("", 100, "off", "", true, 0, false, 0, &id, &err)) << err;
    return id;
  }
  static bool AppendSeg(const std::string &id, std::string *err) {
    return seg_live_append_segment(id, "speech", "live_src", 0, 160, kRate, 0, false, 0.0,
                                   "{\"source\":\"manual\"}", nullptr, nullptr, err);
  }

  fs::path dir_;
};

const StartCodes &Stt() { return so_start_codes_for(StartCodesId::Stt); }

}  // namespace

TEST_F(LiveOutputFixture, AReleasedTextEntryRefusesWritesLikeAWriteById) {
  const std::string id = LiveText();
  auto held = txt_get_live_entry(id);
  ASSERT_NE(held, nullptr);
  std::string err;
  ASSERT_TRUE(txt_live_write_partial(held, "before", &err)) << err;
  EXPECT_FALSE(held->unregistered_.load());
  ASSERT_TRUE(txt_release_buffer(id));
  EXPECT_TRUE(held->unregistered_.load());
  EXPECT_FALSE(txt_live_write_partial(held, "after", &err));
  EXPECT_EQ(0u, err.rfind("TEXT_BUFFER_NOT_FOUND: ", 0)) << err;
  EXPECT_FALSE(txt_live_append_text(held, "x", &err));
  EXPECT_EQ(0u, err.rfind("TEXT_BUFFER_NOT_FOUND: ", 0)) << err;
  EXPECT_FALSE(txt_live_commit_segment(held, "x", {}, {}, "test", "", &err));
  EXPECT_EQ(0u, err.rfind("TEXT_BUFFER_NOT_FOUND: ", 0)) << err;
  // A worker's input look needs no registry lookup: the flag says gone.
  EXPECT_EQ(-1, txt_live_entry_input_state(held, id));
}

TEST_F(LiveOutputFixture, AReleasedTextEntryThatWasFinalizedFirstIsStillGone) {
  const std::string id = LiveText();
  auto held = txt_get_live_entry(id);
  std::string err;
  ASSERT_TRUE(txt_finalize_live(id, &err)) << err;
  EXPECT_FALSE(txt_live_write_partial(held, "x", &err));
  EXPECT_EQ(0u, err.rfind("TEXT_ALREADY_FINALIZED: ", 0)) << err;
  ASSERT_TRUE(txt_release_buffer(id));
  // Released wins over finalized, as a write by id (the id is gone) answers.
  EXPECT_FALSE(txt_live_write_partial(held, "x", &err));
  EXPECT_EQ(0u, err.rfind("TEXT_BUFFER_NOT_FOUND: ", 0)) << err;
}

TEST_F(LiveOutputFixture, AReleasedSegmentEntryIsFlaggedAndRefusesAppends) {
  const std::string id = LiveSeg();
  auto held = seg_get_live_entry(id);
  ASSERT_NE(held, nullptr);
  std::string err;
  ASSERT_TRUE(AppendSeg(id, &err)) << err;
  EXPECT_FALSE(held->unregistered_.load());
  ASSERT_TRUE(seg_release_buffer(id));
  EXPECT_TRUE(held->unregistered_.load());
  EXPECT_FALSE(AppendSeg(id, &err));
  EXPECT_EQ(0u, err.rfind("SEGMENT_BUFFER_NOT_FOUND: ", 0)) << err;
}

TEST_F(LiveOutputFixture, ReleaseAllFlagsEveryHeldEntry) {
  auto text = txt_get_live_entry(LiveText());
  auto seg = seg_get_live_entry(LiveSeg());
  txt_release_all_entries();
  seg_release_all_entries();
  EXPECT_TRUE(text->unregistered_.load());
  EXPECT_TRUE(seg->unregistered_.load());
}

TEST_F(LiveOutputFixture, TheLookTellsRecordingFinalizedAndGonePerKind) {
  const std::string text = LiveText();
  const std::string seg = LiveSeg();
  const std::string audio = LiveAudio();
  struct Case {
    SoInputKind kind;
    std::string id;
    const char *kindName;
    const char *label;
  };
  const Case cases[] = {
      {SoInputKind::Text, text, "liveText", "text"},
      {SoInputKind::Segment, seg, "liveSegment", "segment"},
      {SoInputKind::Audio, audio, "liveAudio", "audio"},
  };
  for (const Case &c : cases) {
    bool finished = true;
    EXPECT_FALSE(so_live_output_look(Stt(), c.kind, c.id, &finished)) << c.id;
    EXPECT_FALSE(finished) << c.id;
  }
  std::string err, code, msg;
  ASSERT_TRUE(txt_finalize_live(text, &err)) << err;
  ASSERT_TRUE(seg_finalize_live(seg, &err)) << err;
  ASSERT_TRUE(pa_finalize_live(audio, &code, &msg)) << msg;
  for (const Case &c : cases) {
    bool finished = false;
    EXPECT_FALSE(so_live_output_look(Stt(), c.kind, c.id, &finished)) << c.id;
    EXPECT_TRUE(finished) << c.id;
  }
  ASSERT_TRUE(txt_release_buffer(text));
  ASSERT_TRUE(seg_release_buffer(seg));
  ASSERT_TRUE(pa_release_buffer(audio));
  for (const Case &c : cases) {
    bool finished = true;
    const SoError gone = so_live_output_look(Stt(), c.kind, c.id, &finished);
    ASSERT_TRUE(gone) << c.id;
    EXPECT_FALSE(finished);
    EXPECT_EQ(BufFail::NotFound, gone.fail);
    EXPECT_STREQ("STT_BUFFER_NOT_FOUND", gone.code);
    EXPECT_EQ(std::string("Output live ") + c.label + " buffer " + c.id +
                  " was released while the pipeline ran",
              gone.message);
    EXPECT_EQ(c.id, gone.bufferId);
    EXPECT_STREQ("output", gone.bufferRole);
    EXPECT_STREQ(c.kindName, gone.bufferKind);
  }
  bool finished = true;
  EXPECT_FALSE(so_live_output_look(Stt(), SoInputKind::Text, "", &finished));
  EXPECT_FALSE(finished);
}

TEST_F(LiveOutputFixture, AMovedAudioOutputKeepsTheCrossModuleCode) {
  const std::string id = LiveAudio();
  std::vector<float> chunk(160, 0.1f);
  std::string code, msg, offlineId;
  ASSERT_TRUE(pa_append_samples_to_live(id, chunk.data(), chunk.size(), kRate, &code, &msg));
  ASSERT_TRUE(pa_finalize_live(id, &code, &msg));
  ASSERT_TRUE(pa_move_live_to_offline_resampled(id, 0, &offlineId, &code, &msg)) << code << msg;
  const SoError gone = so_live_output_look(so_start_codes_for(StartCodesId::Tts),
                                           SoInputKind::Audio, id, nullptr);
  ASSERT_TRUE(gone);
  EXPECT_EQ(BufFail::Moved, gone.fail);
  EXPECT_STREQ("AUDIO_BUFFER_INVALIDATED", gone.code);
  EXPECT_EQ(so_moved_message("Output live audio buffer", id), gone.message);
  EXPECT_STREQ("output", gone.bufferRole);
  pa_release_buffer(offlineId);
}

TEST_F(LiveOutputFixture, TheOutputsOfAPipelineLookGoneFirst) {
  const std::string text = LiveText();
  const std::string seg = LiveSeg();
  SoLiveOutputs outputs(StartCodesId::LanguageId);
  outputs.add(SoInputKind::Text, text).add(SoInputKind::Segment, seg).add(SoInputKind::Segment, "");
  bool finalized = true;
  EXPECT_FALSE(outputs.look(&finalized));
  EXPECT_FALSE(finalized);
  std::string err;
  ASSERT_TRUE(txt_finalize_live(text, &err));
  EXPECT_FALSE(outputs.look(&finalized));
  EXPECT_TRUE(finalized);
  ASSERT_TRUE(seg_release_buffer(seg));
  const SoError gone = outputs.look(&finalized);
  ASSERT_TRUE(gone);
  EXPECT_FALSE(finalized);
  EXPECT_STREQ("LANGUAGE_ID_BUFFER_NOT_FOUND", gone.code);
  EXPECT_EQ(seg, gone.bufferId);
  EXPECT_STREQ("liveSegment", gone.bufferKind);
  EXPECT_TRUE(SoLiveOutputs().empty());
  EXPECT_FALSE(SoLiveOutputs().look(&finalized));
  txt_release_buffer(text);
}

TEST(LiveOutputState, ACodedErrorFromABufferCheckNamesTheBuffer) {
  SoError err;
  err.code = "STT_BUFFER_NOT_FOUND";
  err.message = "Output live text buffer t was released while the pipeline ran";
  err.bufferId = "t";
  err.bufferRole = "output";
  err.bufferKind = "liveText";
  const SoCodedError coded(err);
  EXPECT_EQ("STT_BUFFER_NOT_FOUND", coded.code());
  EXPECT_STREQ(err.message.c_str(), coded.what());
  EXPECT_EQ("t", coded.bufferId());
  EXPECT_STREQ("output", coded.bufferRole());
  EXPECT_STREQ("liveText", coded.bufferKind());
  const SoCodedError plain("X_FAILED", "m");
  EXPECT_EQ(nullptr, plain.bufferRole());
  EXPECT_TRUE(plain.bufferId().empty());
}

// A worker writes into a held text output while the app releases it: every write before the
// release lands, every write after it is refused with TEXT_BUFFER_NOT_FOUND, and the look then
// says gone (TSan: the flag is the only shared state the writer reads without the registry lock).
TEST_F(LiveOutputFixture, AReleaseRacingAHeldTextWriterIsSeenAsGone) {
  for (int round = 0; round < 50; ++round) {
    const std::string id = LiveText();
    auto held = txt_get_live_entry(id);
    std::atomic<bool> go{false};
    std::atomic<bool> released{false};
    bool refused = false;
    bool landedAfterRelease = false;
    std::thread writer([&] {
      while (!go.load()) std::this_thread::yield();
      const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
      while (std::chrono::steady_clock::now() < deadline) {
        const bool after = released.load();
        std::string err;
        if (!txt_live_commit_segment(held, "w", {}, {}, "test", "", &err)) {
          refused = err.rfind("TEXT_BUFFER_NOT_FOUND: ", 0) == 0;
          return;
        }
        if (after) landedAfterRelease = true;
      }
    });
    go.store(true);
    std::this_thread::sleep_for(std::chrono::microseconds(50 + 20 * round));
    ASSERT_TRUE(txt_release_buffer(id));
    released.store(true);
    writer.join();
    EXPECT_TRUE(refused) << "round " << round;
    EXPECT_FALSE(landedAfterRelease) << "round " << round;
    const SoError gone = so_live_output_look(Stt(), SoInputKind::Text, id, nullptr);
    EXPECT_TRUE(gone) << "round " << round;
  }
}

// Segment appends by id racing a release: an append that found the entry just before the erase is
// refused by the flag, never lands in a buffer nobody can reach.
TEST_F(LiveOutputFixture, AReleaseRacingSegmentAppendsNeverLosesAnAppendSilently) {
  for (int round = 0; round < 50; ++round) {
    const std::string id = LiveSeg();
    auto held = seg_get_live_entry(id);
    std::atomic<bool> go{false};
    std::atomic<bool> released{false};
    std::atomic<int> landedAfterRelease{0};
    std::thread writer([&] {
      while (!go.load()) std::this_thread::yield();
      for (;;) {
        const bool after = released.load();
        std::string err;
        if (!AppendSeg(id, &err)) {
          EXPECT_EQ(0u, err.rfind("SEGMENT_BUFFER_NOT_FOUND: ", 0)) << err;
          return;
        }
        if (after) landedAfterRelease.fetch_add(1);
      }
    });
    go.store(true);
    std::this_thread::sleep_for(std::chrono::microseconds(50 + 20 * round));
    ASSERT_TRUE(seg_release_buffer(id));
    released.store(true);
    writer.join();
    EXPECT_EQ(0, landedAfterRelease.load()) << "round " << round;
    EXPECT_TRUE(held->unregistered_.load());
  }
}
