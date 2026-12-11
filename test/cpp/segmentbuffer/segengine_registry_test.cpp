/**
 * Host tests for shared SegEngine (no ORT, no device).
 *
 * Always-on: attach/detach, text_synthetic_auto, speech_energy_silence, continuous_frames.
 * Built with SHERPA_SEG_ENGINE_STUB_INFERENCE so VAD / pyannote stay unlinked.
 *
 * Build: cmake -S test/cpp -B test/cpp/build && cmake --build test/cpp/build --target segengine_host_test
 */
#include "AudioRegistry.h"
#include "PaResample.h"
#include "SegEngine.h"
#include "SegmentRegistry.h"
#include "TextRegistry.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unistd.h>
#include <vector>

// Strong overrides of the weak punctuation hooks in SegEngine.cpp: a scripted fake model.
namespace {
std::function<std::string(const std::string &)> g_fakePunct;
}
extern "C" bool sherpaonnx_punct_online_add_punctuation_if_exists(const std::string &instanceId,
                                                                   const std::string &text,
                                                                   std::string *outText) {
  if (instanceId != "fake-punct" || !g_fakePunct) return false;
  *outText = g_fakePunct(text);
  return true;
}
extern "C" bool sherpaonnx_punct_online_has_instance(const std::string &instanceId) {
  return instanceId == "fake-punct";
}

namespace fs = std::filesystem;

namespace {

class SegEngineFixture : public ::testing::Test {
 protected:
  void SetUp() override {
    cacheDir_ = fs::temp_directory_path() / ("segengine_host_" + std::to_string(::getpid()));
    fs::create_directories(cacheDir_);
    const std::string cache = cacheDir_.string();
    txt_configure_cache_dir(cache);
    pa_configure_cache_dir(cache);
    pa_configure_threshold(4ULL * 1024ULL * 1024ULL * 1024ULL);
    seg_configure_cache_dir(cache);
  }

  void TearDown() override {
    seg_engine_release_all();
    txt_release_all_entries();
    seg_release_all_entries();
    std::error_code ec;
    fs::remove_all(cacheDir_, ec);
  }

  std::string makeLiveText() {
    std::string id;
    std::string err;
    EXPECT_TRUE(txt_create_live(4096, 64, false, 0, "off", "", false, 0, &id, &err)) << err;
    return id;
  }

  std::string makeLiveAudio() {
    std::string id;
    std::string code;
    std::string err;
    EXPECT_TRUE(pa_create_live(16000, 1, 2.0, "", false, 0, &id, &code, &err)) << err;
    return id;
  }

  fs::path cacheDir_;
};

TEST_F(SegEngineFixture, AttachDetachAndRejectDuplicate) {
  const std::string bufferId = makeLiveText();
  ASSERT_FALSE(bufferId.empty());
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 32;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
  EXPECT_FALSE(info.engineId.empty());
  EXPECT_EQ(info.domain, "text");
  EXPECT_EQ(info.state, "active");
  EXPECT_EQ(info.attachedBufferId, bufferId);

  SegEngineInfoSnapshot again;
  EXPECT_FALSE(seg_engine_attach(bufferId, "text", policy, &again, &code, &error));
  EXPECT_EQ(code, "SEGMENTATION_ENGINE_ALREADY_ATTACHED");

  SegEngineInfoSnapshot fetched;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error)) << error;
  EXPECT_EQ(fetched.engineId, info.engineId);

  EXPECT_FALSE(seg_engine_detach("missing-engine", false, &error));
  ASSERT_TRUE(seg_engine_detach(info.engineId, false, &error)) << error;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error));
  EXPECT_EQ(fetched.state, "detached");
  EXPECT_FALSE(seg_engine_detach(info.engineId, false, &error));
}

TEST_F(SegEngineFixture, AttachToMovedLiveAudioIdAnswersInvalidated) {
  const std::string bufferId = makeLiveAudio();
  ASSERT_FALSE(bufferId.empty());
  std::string code;
  std::string error;
  std::string offlineId;
  std::vector<float> samples(1600, 0.1f);
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, samples.data(), samples.size(), 16000, &code,
                                        &error))
      << error;
  ASSERT_TRUE(pa_finalize_live(bufferId, &code, &error)) << error;
  ASSERT_TRUE(pa_move_live_to_offline_resampled(bufferId, 0, &offlineId, &code, &error)) << error;
  ASSERT_TRUE(pa_is_live_invalidated(bufferId));

  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  SegEngineInfoSnapshot info;
  EXPECT_FALSE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error));
  EXPECT_EQ(code, "AUDIO_BUFFER_INVALIDATED");
  // seg_fail prefixes the code; the bridges strip it before it reaches JS.
  EXPECT_EQ(error, "AUDIO_BUFFER_INVALIDATED: Input live audio buffer " + bufferId +
                       " was moved into an offline buffer and is no longer valid");

  SegEngineInfoSnapshot unknown;
  EXPECT_FALSE(seg_engine_attach("live_unknown", "speech", policy, &unknown, &code, &error));
  EXPECT_EQ(code, "SEGMENTATION_BUFFER_STATE_INVALID");

  // The moved id and the offline buffer it became are both released here.
  pa_release_buffer(bufferId);
  pa_release_buffer(offlineId);
}

TEST_F(SegEngineFixture, TextSyntheticCommitsOnLength) {
  const std::string bufferId = makeLiveText();
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 5;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;

  auto live = txt_get_live_entry(bufferId);
  ASSERT_TRUE(live);
  live->writePartial("abcdefgh");
  EXPECT_EQ(live->segmentCount(), 1);
  EXPECT_EQ(live->snapshotText(), "fgh");

  ASSERT_TRUE(seg_engine_flush(info.engineId, &error));
  EXPECT_EQ(live->segmentCount(), 2);
  EXPECT_TRUE(live->snapshotText().empty());

  SegEngineInfoSnapshot fetched;
  ASSERT_TRUE(seg_engine_get_info(info.engineId, &fetched, &code, &error));
  EXPECT_GE(fetched.totalSegmentsCommitted, 2);
}

TEST_F(SegEngineFixture, TextSyntheticCommitsOnSentenceBoundary) {
  const std::string bufferId = makeLiveText();
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 200;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
  auto live = txt_get_live_entry(bufferId);
  ASSERT_TRUE(live);
  live->writePartial("Hi. There");
  EXPECT_EQ(live->segmentCount(), 1);
  EXPECT_EQ(live->snapshotText(), " There");
}

TEST_F(SegEngineFixture, SpeechEnergySilenceCommitsQuietAudio) {
  const std::string bufferId = makeLiveAudio();
  ASSERT_FALSE(bufferId.empty());
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  policy.minSegmentMs = 100;
  policy.maxSegmentMs = 10000;
  policy.silenceThresholdMs = 50;
  policy.hangoverMs = 0;
  policy.energyThresholdDb = 0.0;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error)) << error;
  EXPECT_FALSE(info.segmentBufferId.empty());

  std::vector<float> silence(1600, 0.0f);
  std::string appendCode;
  std::string appendError;
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, silence.data(), silence.size(), 16000, &appendCode,
                                        &appendError))
      << appendError;

  auto seg = seg_get_live_entry(info.segmentBufferId);
  ASSERT_TRUE(seg);
  const auto records = seg->snapshotWindow();
  ASSERT_EQ(records.size(), 1u);
  std::string reason;
  std::string source;
  int64_t createdAtMs = 0;
  int segmentIndex = -1;
  ASSERT_TRUE(seg_engine_peek_annotation(records[0].id, &reason, &source, &createdAtMs, &segmentIndex));
  EXPECT_EQ(reason, "energy_silence");
  EXPECT_EQ(source, "segmentation_engine");
}

TEST_F(SegEngineFixture, ContinuousFramesCheckpoint) {
  const std::string bufferId = makeLiveAudio();
  SegEnginePolicy policy;
  policy.evaluator = "continuous_frames";
  policy.checkpointIntervalMs = 100;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "speech", policy, &info, &code, &error)) << error;

  std::vector<float> samples(1600, 0.1f);
  std::string appendCode;
  std::string appendError;
  ASSERT_TRUE(pa_append_samples_to_live(bufferId, samples.data(), samples.size(), 16000, &appendCode,
                                        &appendError))
      << appendError;

  auto seg = seg_get_live_entry(info.segmentBufferId);
  ASSERT_TRUE(seg);
  const auto records = seg->snapshotWindow();
  ASSERT_EQ(records.size(), 1u);
  std::string reason;
  ASSERT_TRUE(seg_engine_peek_annotation(records[0].id, &reason, nullptr, nullptr, nullptr));
  EXPECT_EQ(reason, "policy_checkpoint");
}

TEST_F(SegEngineFixture, OfflineTextSynthetic) {
  std::string bufferId;
  std::string err;
  ASSERT_TRUE(txt_create_offline_from_text("Hello. World", "", "", "", &bufferId, &err)) << err;
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 200;
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_segment_offline(bufferId, "text", policy, &segments, &outId, &count, &code,
                                         &error))
      << error;
  EXPECT_EQ(outId, bufferId);
  EXPECT_GE(count, 2);
  ASSERT_GE(segments.size(), 2u);
  EXPECT_EQ(segments[0].text, "Hello.");
  EXPECT_EQ(segments[0].reason, "punctuation");
}

TEST_F(SegEngineFixture, OfflineTextCutsALongSentenceByLength) {
  std::string bufferId;
  std::string err;
  // One sentence of 59 characters, its full stop only at the end.
  ASSERT_TRUE(txt_create_offline_from_text(
      "one two three four five six seven eight nine ten eleven twelve.", "", "", "",
      &bufferId, &err))
      << err;
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = true;
  policy.maxLengthChars = 20;
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_segment_offline(bufferId, "text", policy, &segments, &outId, &count, &code,
                                         &error))
      << error;
  ASSERT_GE(segments.size(), 3u);
  for (const auto &seg : segments) {
    EXPECT_LE(seg.endOffset - seg.startOffset, 20) << seg.text;
  }
  EXPECT_EQ(segments[0].reason, "length_limit");
}

// The speech segmenter reads samples as one mono stream: a multi-channel offline buffer
// would give wrong segment times, so it is refused (the caller decodes with forceMono).
TEST_F(SegEngineFixture, OfflineSpeechRejectsMultiChannelBuffer) {
  std::vector<float> stereo(48000 * 2, 0.0f);  // 1 s of two channels, interleaved
  std::string json;
  std::string err;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(stereo.data(), stereo.size(), 48000, 2, &json, &err,
                                             &errMsg))
      << errMsg;
  const auto idPos = json.find("off_");
  ASSERT_NE(idPos, std::string::npos) << json;
  const std::string bufferId = json.substr(idPos, json.find('"', idPos) - idPos);
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  EXPECT_FALSE(seg_engine_segment_offline(bufferId, "speech", policy, &segments, &outId, &count,
                                          &code, &error));
  EXPECT_EQ(code, "AUDIO_INVALID_ARGUMENT") << error;
  EXPECT_NE(error.find("mono"), std::string::npos) << error;
}

TEST_F(SegEngineFixture, OfflineSpeechAcceptsMonoBuffer) {
  std::vector<float> mono(48000, 0.0f);
  std::string json;
  std::string err;
  std::string errMsg;
  ASSERT_TRUE(pa_create_offline_from_samples(mono.data(), mono.size(), 48000, 1, &json, &err,
                                             &errMsg))
      << errMsg;
  const auto idPos = json.find("off_");
  ASSERT_NE(idPos, std::string::npos) << json;
  const std::string bufferId = json.substr(idPos, json.find('"', idPos) - idPos);
  SegEnginePolicy policy;
  policy.evaluator = "speech_energy_silence";
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  EXPECT_TRUE(seg_engine_segment_offline(bufferId, "speech", policy, &segments, &outId, &count,
                                         &code, &error))
      << code << " " << error;
}


// Punctuation-assisted commit: the boundary found in the punctuated text must be mapped back to
// the un-punctuated partial (the model inserts commas, full stops and spaces before it).
class SegAssistedCommitTest : public SegEngineFixture {
 protected:
  void TearDown() override {
    g_fakePunct = nullptr;
    SegEngineFixture::TearDown();
  }

  // Scripts the fake model: `punctuated` for exactly `input`, the text unchanged for any other
  // input (the remainder re-evaluated after a commit).
  static void script(const std::string &input, const std::string &punctuated) {
    g_fakePunct = [input, punctuated](const std::string &t) { return t == input ? punctuated : t; };
  }

  // Writes `partial` into a live text buffer with the assisted policy; returns committed text.
  std::string commitFor(const std::string &partial, std::string *remainder, int maxLength = 1000) {
    const std::string bufferId = makeLiveText();
    SegEnginePolicy policy;
    policy.evaluator = "text_punctuation_assisted";
    policy.punctuationInstanceId = "fake-punct";
    policy.sentenceBoundary = true;
    policy.maxLengthChars = maxLength;
    SegEngineInfoSnapshot info;
    std::string code;
    std::string error;
    EXPECT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
    auto live = txt_get_live_entry(bufferId);
    live->writePartial(partial);
    *remainder = live->snapshotText();
    return partial.substr(0, partial.size() - remainder->size());
  }
};

TEST_F(SegAssistedCommitTest, InsertedCommaBeforeBoundaryDoesNotShiftCut) {
  script("hello world how", "hello, world. how");
  std::string rest;
  EXPECT_EQ(commitFor("hello world how", &rest), "hello world");
  EXPECT_EQ(rest, " how");
}

TEST_F(SegAssistedCommitTest, MultipleInsertedMarksAndCapitalisation) {
  script("well hello there world and more", "Well, hello, there, world! And more");
  std::string rest;
  EXPECT_EQ(commitFor("well hello there world and more", &rest), "well hello there world");
  EXPECT_EQ(rest, " and more");
}

// Non-ASCII letters match as whole characters and full-width marks inserted by the model are skipped.
TEST_F(SegAssistedCommitTest, NonAsciiLettersAndInsertedFullWidthMarksKeepCharactersWhole) {
  const std::string in = "gr\xC3\xBC\xC3\x9F" "e f\xC3\xBCr \xC3\xBC" "ber na";
  script(in, "gr\xC3\xBC\xC3\x9F" "e\xEF\xBC\x8C" "f\xC3\xBCr \xC3\xBC" "ber\xE3\x80\x82" "na");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "gr\xC3\xBC\xC3\x9F" "e f\xC3\xBCr \xC3\xBC" "ber");
  EXPECT_EQ(rest, " na");
}

TEST_F(SegAssistedCommitTest, ChineseWithSpacesWhereModelDropsWhitespace) {
  const std::string in = "你好 我是 小明 今天 天气 很好";
  script(in, "你好，我是小明。今天天气很好。");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "你好 我是 小明");
  EXPECT_EQ(rest, " 今天 天气 很好");
}

TEST_F(SegAssistedCommitTest, ChineseEnglishCodeSwitch) {
  const std::string in = "我们 meeting 明天 开始 好吗 对";
  script(in, "我们meeting明天开始，好吗？对。");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "我们 meeting 明天 开始 好吗");
  EXPECT_EQ(rest, " 对");
}

TEST_F(SegAssistedCommitTest, FullWidthCjkWithoutSpaces) {
  const std::string in = "你好我是小明今天天气很好";
  script(in, "你好，我是小明。今天天气很好。");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "你好我是小明");
  EXPECT_EQ(rest, "今天天气很好");
}

TEST_F(SegAssistedCommitTest, FullWidthTrailingStopIsCommitted) {
  const std::string in = "你好我是小明。";
  script(in, "你好，我是小明。");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), in);
  EXPECT_TRUE(rest.empty());
}

TEST_F(SegAssistedCommitTest, FullWidthStopAddedAfterLastCharacterCommitsEverything) {
  const std::string in = "你好我是小明";
  script(in, "你好，我是小明。");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), in);
  EXPECT_TRUE(rest.empty());
}

TEST_F(SegAssistedCommitTest, ExistingSourcePunctuationIsMatched) {
  script("hello. world how", "Hello. World, how");
  std::string rest;
  EXPECT_EQ(commitFor("hello. world how", &rest), "hello.");
  EXPECT_EQ(rest, " world how");
}

TEST_F(SegAssistedCommitTest, SourceMarkReplacedByModelStaysInCommittedPart) {
  script("hello, world how", "hello. world how");
  std::string rest;
  EXPECT_EQ(commitFor("hello, world how", &rest), "hello,");
  EXPECT_EQ(rest, " world how");
}

TEST_F(SegAssistedCommitTest, EmojiKeptByModelIsMatched) {
  const std::string in = "ok \xF0\x9F\x98\x80 great fine";
  script(in, "Ok \xF0\x9F\x98\x80 great. Fine");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "ok \xF0\x9F\x98\x80 great");
  EXPECT_EQ(rest, " fine");
}

TEST_F(SegAssistedCommitTest, LowercaseIBecomesUppercase) {
  script("i went home and slept", "I went home. And slept");
  std::string rest;
  EXPECT_EQ(commitFor("i went home and slept", &rest), "i went home");
  EXPECT_EQ(rest, " and slept");
}

TEST_F(SegAssistedCommitTest, NewlineInSourceIsDroppedByModel) {
  script("hello\nworld how", "hello world. how");
  std::string rest;
  EXPECT_EQ(commitFor("hello\nworld how", &rest), "hello\nworld");
  EXPECT_EQ(rest, " how");
}

TEST_F(SegAssistedCommitTest, UnexplainedRewriteCommitsNothing) {
  script("hello world how", "Hi there. how");
  std::string rest;
  EXPECT_EQ(commitFor("hello world how", &rest), "");
  EXPECT_EQ(rest, "hello world how");
}

TEST_F(SegAssistedCommitTest, NonAsciiCaseChangeCommitsNothing) {
  const std::string in = "\xC3\x9C" "ber alles gut";
  script(in, "\xC3\xBC" "ber, alles. gut");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "");
  EXPECT_EQ(rest, in);
}

TEST_F(SegAssistedCommitTest, NormalisedAccentCommitsNothing) {
  const std::string in = "cafe\xCC\x81 ouvert ici";  // decomposed e + combining acute
  script(in, "caf\xC3\xA9 ouvert. ici");
  std::string rest;
  EXPECT_EQ(commitFor(in, &rest), "");
  EXPECT_EQ(rest, in);
}

// Length-limit fallback without a space must not split a UTF-8 character.
TEST_F(SegAssistedCommitTest, LengthLimitCutsCjkOnCharacterBoundary) {
  const std::string in = "你好我是小明";
  script(in, in);
  std::string rest;
  const std::string committed = commitFor(in, &rest, 4);
  EXPECT_EQ(committed, "你好我是小");
  EXPECT_EQ(rest, "明");
}

TEST_F(SegAssistedCommitTest, BoundaryAtEndCommitsEverything) {
  script("hello world", "Hello, world.");
  std::string rest;
  EXPECT_EQ(commitFor("hello world", &rest), "hello world");
  EXPECT_TRUE(rest.empty());
}

TEST_F(SegAssistedCommitTest, NoBoundaryCommitsNothing) {
  script("hello world and more", "Hello, world and more");
  std::string rest;
  EXPECT_EQ(commitFor("hello world and more", &rest), "");
  EXPECT_EQ(rest, "hello world and more");
}

// A mark the model inserts inside a number must not cut the number in two.
TEST_F(SegAssistedCommitTest, MarkInsertedInsideNumberCommitsNothing) {
  script("it is 35 percent", "It is 3.5 percent.");
  std::string rest;
  EXPECT_EQ(commitFor("it is 35 percent", &rest), "it is 35 percent");
  EXPECT_TRUE(rest.empty());
  script("it is 35", "It is 3. 5");
  EXPECT_EQ(commitFor("it is 35", &rest), "");
  EXPECT_EQ(rest, "it is 35");
}

// A decimal point is not a sentence end, neither in the punctuated nor in the plain path.
TEST_F(SegAssistedCommitTest, DecimalPointIsNotABoundary) {
  script("it is 3.5 percent and more", "It is 3.5 percent. And more");
  std::string rest;
  EXPECT_EQ(commitFor("it is 3.5 percent and more", &rest), "it is 3.5 percent");
  EXPECT_EQ(rest, " and more");
}

TEST_F(SegAssistedCommitTest, DottedAbbreviationIsNotABoundary) {
  script("use e.g. tea and then coffee", "Use e.g. tea. And then coffee");
  std::string rest;
  EXPECT_EQ(commitFor("use e.g. tea and then coffee", &rest), "use e.g. tea");
  EXPECT_EQ(rest, " and then coffee");
}

// The model adds words the source does not contain before the boundary: no commit.
TEST_F(SegAssistedCommitTest, ModelAddsWordsAtEndCommitsNothing) {
  script("hello world", "Hello world and more.");
  std::string rest;
  EXPECT_EQ(commitFor("hello world", &rest), "");
  EXPECT_EQ(rest, "hello world");
}

// A remainder that starts with spaces must not become a whitespace-only length-limit segment.
TEST_F(SegEngineFixture, LengthLimitNeverEmitsAWhitespaceOnlySegment) {
  std::string bufferId;
  std::string err;
  ASSERT_TRUE(txt_create_offline_from_text("  abcdefghijkl mnopqrstuvwxyz", "", "", "", &bufferId,
                                           &err))
      << err;
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 8;
  std::vector<SegOfflineTextSegment> segments;
  std::string outId;
  int count = 0;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_segment_offline(bufferId, "text", policy, &segments, &outId, &count, &code,
                                         &error))
      << error;
  ASSERT_FALSE(segments.empty());
  for (const auto &seg : segments) {
    EXPECT_NE(seg.text.find_first_not_of(' '), std::string::npos) << "[" << seg.text << "]";
  }
}

TEST_F(SegAssistedCommitTest, LiveLengthLimitNeverEmitsAWhitespaceOnlySegment) {
  const std::string in = "  abcdefghijkl mnopqrstuvwxyz";
  script(in, in);
  const std::string bufferId = makeLiveText();
  SegEnginePolicy policy;
  policy.evaluator = "text_synthetic_auto";
  policy.sentenceBoundary = false;
  policy.maxLengthChars = 8;
  SegEngineInfoSnapshot info;
  std::string code;
  std::string error;
  ASSERT_TRUE(seg_engine_attach(bufferId, "text", policy, &info, &code, &error)) << error;
  auto live = txt_get_live_entry(bufferId);
  live->writePartial(in);
  const auto segments = live->getSegments(0, 100);
  ASSERT_FALSE(segments.empty());
  for (const auto &seg : segments) {
    EXPECT_NE(seg.text.find_first_not_of(' '), std::string::npos) << "[" << seg.text << "]";
  }
}

// An opening bracket after the matched word starts the next token and stays in the remainder.
TEST_F(SegAssistedCommitTest, OpeningBracketAfterWordStaysInRemainder) {
  script("see this(note) later", "See this. (note) later");
  std::string rest;
  EXPECT_EQ(commitFor("see this(note) later", &rest), "see this");
  EXPECT_EQ(rest, "(note) later");
}

}  // namespace
