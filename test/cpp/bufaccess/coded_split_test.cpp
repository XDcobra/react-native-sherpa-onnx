/**
 * so_coded_split accepts exactly what the strict parsers it replaces agreed on: the C++
 * txt_split_coded_error, the Kotlin `^(TEXT_|SEGMENT_[A-Z0-9_]+): (.*)$` (DOT_MATCHES_ALL)
 * decoders and the iOS segSplitCodedError regex. The lenient iOS text split (first ':' plus a
 * whitelist) is not reproduced: an unknown TEXT_ code stays coded instead of becoming internal.
 */
#include "CodedSplit.h"
#include "SpoolMode.h"

#include <gtest/gtest.h>

#include <string>

namespace {

struct Case {
  const char *raw;
  bool coded;
  const char *code;
  const char *message;
};

}  // namespace

TEST(CodedSplitTest, MatchesTheStrictParsers) {
  const Case cases[] = {
      {"TEXT_SPOOL_WRITE_FAILED: disk full", true, "TEXT_SPOOL_WRITE_FAILED", "disk full"},
      {"TEXT_X: m", true, "TEXT_X", "m"},
      {"TEXT_FOO: ", true, "TEXT_FOO", ""},
      {"TEXT_FOO: a: b", true, "TEXT_FOO", "a: b"},
      {"TEXT_FOO: line1\nline2", true, "TEXT_FOO", "line1\nline2"},
      {"TEXT_9_A: x", true, "TEXT_9_A", "x"},
      {"TEXT__: x", true, "TEXT__", "x"},
      {"TEXT_: x", false, nullptr, nullptr},
      {"TEXT_FOO:x", false, nullptr, nullptr},
      {"TEXT_FOO:", false, nullptr, nullptr},
      {"TEXT_FOO : x", false, nullptr, nullptr},
      {"TEXT_foo: x", false, nullptr, nullptr},
      {"TEXT_A:B: x", false, nullptr, nullptr},
      {"text_foo: x", false, nullptr, nullptr},
      {"Live text buffer not found: txt_1", false, nullptr, nullptr},
      {"Unknown mode: x", false, nullptr, nullptr},
      {"SEGMENT_INVALID_ARGUMENT: bad", false, nullptr, nullptr},
      {"", false, nullptr, nullptr},
      {": x", false, nullptr, nullptr},
  };
  for (const Case &c : cases) {
    std::string code = "untouched", message = "untouched";
    const bool coded = so_coded_split(c.raw, {"TEXT_"}, &code, &message);
    EXPECT_EQ(coded, c.coded) << c.raw;
    if (c.coded) {
      EXPECT_EQ(code, c.code) << c.raw;
      EXPECT_EQ(message, c.message) << c.raw;
    } else {
      EXPECT_EQ(code, "untouched") << c.raw;
      EXPECT_EQ(message, "untouched") << c.raw;
    }
  }
}

TEST(CodedSplitTest, AcceptsAnyAllowedPrefix) {
  std::string code, message;
  EXPECT_TRUE(so_coded_split("SEGMENT_INVALID_ARGUMENT: bad", {"TEXT_", "SEGMENT_"}, &code,
                             &message));
  EXPECT_EQ(code, "SEGMENT_INVALID_ARGUMENT");
  EXPECT_EQ(message, "bad");
  // SEGMENTATION_* never matches SEGMENT_ + code: the prefix is literal, the rest must follow it.
  EXPECT_TRUE(so_coded_split("SEGMENTATION_BUFFER_STATE_INVALID: x", {"SEGMENT_"}, &code, &message) ==
              false);
  EXPECT_TRUE(so_coded_split("SEGMENTATION_BUFFER_STATE_INVALID: x", {"SEGMENTATION_"}, &code,
                             &message));
  EXPECT_FALSE(so_coded_split("TEXT_X: m", {}, &code, &message));
  EXPECT_TRUE(so_coded_split("TEXT_X: m", {"TEXT_"}, nullptr, nullptr));
}

TEST(CodedSplitTest, CodedErrorOfKeepsTheCodeOrFallsBack) {
  const SoCodedError coded =
      so_coded_error_of("TEXT_ALREADY_FINALIZED: Live text buffer is finalized: t1", {"TEXT_"},
                        "TEXT_INTERNAL_ERROR", "fallback");
  EXPECT_EQ(coded.code(), "TEXT_ALREADY_FINALIZED");
  EXPECT_STREQ(coded.message(), "Live text buffer is finalized: t1");

  // Another family's code is not taken over: the whole text stays the message.
  const SoCodedError foreign = so_coded_error_of("SEGMENT_INVALID_ARGUMENT: x", {"TEXT_"},
                                                 "TEXT_INTERNAL_ERROR", "fallback");
  EXPECT_EQ(foreign.code(), "TEXT_INTERNAL_ERROR");
  EXPECT_STREQ(foreign.message(), "SEGMENT_INVALID_ARGUMENT: x");

  const SoCodedError empty =
      so_coded_error_of("", {"SEGMENT_"}, "SEGMENT_INTERNAL_ERROR", "Failed to create");
  EXPECT_EQ(empty.code(), "SEGMENT_INTERNAL_ERROR");
  EXPECT_STREQ(empty.message(), "Failed to create");

  const SoCodedError detached = so_coded_error_of(
      "SEGMENTATION_ENGINE_DETACHED: Segmentation engine not found: e1",
      {"SEGMENTATION_", "SEGMENT_"}, "SEGMENTATION_ENGINE_DETACHED", "fallback");
  EXPECT_EQ(detached.code(), "SEGMENTATION_ENGINE_DETACHED");
  EXPECT_STREQ(detached.message(), "Segmentation engine not found: e1");
}

TEST(SpoolModeTest, OneParserForEveryLiveBuffer) {
  SoSpoolMode mode = SoSpoolMode::Off;
  EXPECT_TRUE(so_parse_spool_mode("off", &mode));
  EXPECT_EQ(mode, SoSpoolMode::Off);
  EXPECT_TRUE(so_parse_spool_mode(" AUTO ", &mode));
  EXPECT_EQ(mode, SoSpoolMode::Auto);
  EXPECT_TRUE(so_parse_spool_mode("On", &mode));
  EXPECT_EQ(mode, SoSpoolMode::On);
  mode = SoSpoolMode::Off;
  EXPECT_TRUE(so_parse_spool_mode("", &mode));
  EXPECT_EQ(mode, SoSpoolMode::On);
  mode = SoSpoolMode::Off;
  EXPECT_FALSE(so_parse_spool_mode("disk", &mode));
  EXPECT_FALSE(so_parse_spool_mode("o n", &mode));
  EXPECT_EQ(mode, SoSpoolMode::Off);  // untouched on a refusal
}
