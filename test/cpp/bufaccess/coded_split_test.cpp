/**
 * so_coded_split accepts exactly what the strict parsers it replaces agreed on: the C++
 * txt_split_coded_error, the Kotlin `^(TEXT_|SEGMENT_[A-Z0-9_]+): (.*)$` (DOT_MATCHES_ALL)
 * decoders and the iOS segSplitCodedError regex. The lenient iOS text split (first ':' plus a
 * whitelist) is not reproduced: an unknown TEXT_ code stays coded instead of becoming internal.
 */
#include "CodedSplit.h"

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
