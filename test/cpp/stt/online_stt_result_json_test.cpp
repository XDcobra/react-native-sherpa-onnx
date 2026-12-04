#include "sherpa-onnx-online-stt-result-json.h"

#include <gtest/gtest.h>

#include <string>

namespace {

// Shape of sherpa_onnx::OnlineRecognizerResult::AsJsonString() (upstream
// sherpa-onnx/csrc/online-recognizer.cc).
std::string Json(const std::string& text, const std::string& startTime) {
  return "{ \"text\": \"" + text +
         "\", \"tokens\": [\"a\"], \"timestamps\": [0.00], \"ys_probs\": [], "
         "\"lm_probs\": [], \"context_scores\": [], \"segment\": 1, "
         "\"words\": [], \"num_trailing_blanks\": 0, \"start_time\": " +
         startTime + ", \"is_final\": false, \"is_eof\": false}";
}

TEST(OnlineSttResultJson, ReadsStartTime) {
  double s = -1;
  ASSERT_TRUE(sherpaonnx::ParseOnlineResultStartTimeSeconds(Json("hi", "12.34"), &s));
  EXPECT_DOUBLE_EQ(s, 12.34);
}

TEST(OnlineSttResultJson, ZeroIsAValue) {
  double s = -1;
  ASSERT_TRUE(sherpaonnx::ParseOnlineResultStartTimeSeconds(Json("hi", "0.00"), &s));
  EXPECT_DOUBLE_EQ(s, 0.0);
}

TEST(OnlineSttResultJson, TextCannotSpoofTheKey) {
  // The text is quoted by upstream, so an embedded key arrives escaped.
  double s = -1;
  ASSERT_TRUE(sherpaonnx::ParseOnlineResultStartTimeSeconds(
      Json("say \\\"start_time\\\": 99.00 now", "3.50"), &s));
  EXPECT_DOUBLE_EQ(s, 3.5);
}

TEST(OnlineSttResultJson, MissingOrMalformed) {
  double s = -1;
  EXPECT_FALSE(sherpaonnx::ParseOnlineResultStartTimeSeconds("{\"text\": \"x\"}", &s));
  EXPECT_FALSE(sherpaonnx::ParseOnlineResultStartTimeSeconds("{\"start_time\": null}", &s));
  EXPECT_FALSE(sherpaonnx::ParseOnlineResultStartTimeSeconds("", &s));
}

}  // namespace
