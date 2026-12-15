// Host tests for the lenient UTF-8 decoder behind sherpaonnx::NewJStringUtf8.
// Regression: STT byte-level BPE tokens with a partial multi-byte character
// (0xE6 0xB5) aborted the app via NewStringUTF under CheckJNI.
#include <gtest/gtest.h>

#include <string>

#include "jni/utf8_lenient.h"
#include "textbuffer/TxtUtf16Codec.h"
#include "document/DocUtf16.h"

namespace {

std::u16string Decode(const std::string& s) {
  return sherpaonnx::Utf8ToUtf16Lenient(s.data(), s.size());
}

TEST(Utf8Lenient, AsciiAndMultiByte) {
  EXPECT_EQ(Decode("abc"), u"abc");
  EXPECT_EQ(Decode("\xc3\xa4"), u"ä");
  EXPECT_EQ(Decode("\xe6\xb5\xb7"), u"海");
}

TEST(Utf8Lenient, TruncatedSequenceFromBpeToken) {
  EXPECT_EQ(Decode("\xe6\xb5"), u"�");
  EXPECT_EQ(Decode("\xe6\xb5" "a"), u"�" "a");
}

TEST(Utf8Lenient, SupplementaryBecomesSurrogatePair) {
  EXPECT_EQ(Decode("\xf0\x9f\x98\x80"), u"\U0001F600");
}

TEST(Utf8Lenient, InvalidBytesBecomeReplacement) {
  EXPECT_EQ(Decode("\x80" "x"), u"�" "x");
  EXPECT_EQ(Decode("\xc0\x80"), u"�");      // overlong NUL
  EXPECT_EQ(Decode("\xed\xa0\x80"), u"�");  // encoded surrogate
  EXPECT_EQ(Decode("\xff"), u"�");
}

TEST(Utf8Lenient, EmbeddedNulIsKept) {
  EXPECT_EQ(Decode(std::string("a\0b", 3)), std::u16string(u"a\0b", 3));
}

// The encoder behind sherpaonnx::JStringToUtf8 (Java String -> standard UTF-8).
std::string Encode(const std::u16string& s) {
  return sherpaonnx::Utf16ToUtf8Lenient(s.data(), s.size());
}

TEST(Utf16ToUtf8Lenient, AsciiMultiByteAndPairs) {
  EXPECT_EQ(Encode(u"abc"), "abc");
  EXPECT_EQ(Encode(u"ä海"), "\xc3\xa4\xe6\xb5\xb7");
  EXPECT_EQ(Encode(u"\U0001F600"), "\xf0\x9f\x98\x80");
}

TEST(Utf16ToUtf8Lenient, LoneSurrogatesBecomeReplacement) {
  const std::string fffd = "\xef\xbf\xbd";
  EXPECT_EQ(Encode(std::u16string(1, char16_t(0xD83D))), fffd);                // lone high at the end
  EXPECT_EQ(Encode(std::u16string{char16_t(0xD83D), u'a'}), fffd + "a");        // high without low
  EXPECT_EQ(Encode(std::u16string{u'a', char16_t(0xDE00)}), "a" + fffd);        // lone low
  EXPECT_EQ(Encode(std::u16string{char16_t(0xDE00), char16_t(0xD83D)}), fffd + fffd);  // reversed
}

TEST(Utf16ToUtf8Lenient, NulStaysOneByte) {
  EXPECT_EQ(Encode(std::u16string(u"a\0b", 3)), std::string("a\0b", 3));
}

TEST(Utf16ToUtf8Lenient, RoundTripsThroughTheDecoder) {
  const std::u16string text = u"Grüße 海 \U0001F600";
  EXPECT_EQ(Decode(Encode(text)), text);
}

TEST(Utf8Offsets, TruncatedSequencesCountOneUnitPerInvalidByte) {
  for (const auto& [text, units] : std::vector<std::pair<std::string, int>>{
           {"\xe2\x82", 2}, {"\xc3", 1}, {"\xf0\x9f\x98", 3}, {"\xf8", 1},
           {"\xf0\x9f\x98\x80", 2}, {"A海😀", 4}, {std::string("a\0b", 3), 3},
           {"\xe2x\x80", 3}, {"\xed\xa0\x80", 3}}) {
    EXPECT_EQ(sherpaonnx::Utf16Length(text), units);
    EXPECT_EQ(sherpa_onnx::document::Utf16LengthOfUtf8(text), units);
    EXPECT_EQ(txt_utf16_length(text), units);
    EXPECT_EQ(txt_utf16_from_utf8(text).size(), units);
    EXPECT_EQ(txt_utf16_slice_units(text, 0, units), txt_utf16_from_utf8(text));
    EXPECT_EQ(txt_utf16_slice(text, 0, units), text);
  }
}

TEST(Utf8Offsets, StrictRejectsWithoutConsumingAndLenientMakesProgress) {
  for (const char* bad : {"\xc0\x80", "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xc3", "\xe2x"}) {
    size_t i = 0;
    char32_t cp = 0;
    EXPECT_FALSE(sherpaonnx::Utf8DecodeOne(bad, i, cp));
    EXPECT_EQ(i, 0u);
    EXPECT_EQ(sherpaonnx::Utf8DecodeLenient(bad, i), 0xfffd);
    EXPECT_EQ(i, 1u);
  }
}

}  // namespace
