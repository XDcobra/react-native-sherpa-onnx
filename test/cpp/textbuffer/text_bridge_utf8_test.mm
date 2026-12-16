#include "PunctuationTextInputNormalization.hpp"
#include "SoObjC.h"
#include "TextRegistry.h"
#include "TxtString.h"

#include <gtest/gtest.h>

TEST(TextBridgeUtf8, PunctuationKeepsNulAndReplacesLoneSurrogates) {
  @autoreleasepool {
    EXPECT_EQ(punct_text_input_normalization::normalize("ÉCOLE", "lower"), "école");
    EXPECT_EQ(punct_text_input_normalization::normalize("I", "lower"), "i");
    EXPECT_EQ(punct_text_input_normalization::normalize("ÉCOLE", "none"), "ÉCOLE");
    const unichar units[] = {'I', 0, 0xd800, 'A', 0xdc00};
    NSString *input = [NSString stringWithCharacters:units length:5];
    const auto bytes = Utf8FromNSString(input);
    EXPECT_EQ(bytes, std::string("I\0", 2) + "�A�");
    EXPECT_EQ(punct_text_input_normalization::normalize(bytes, "none"), bytes);
    const auto lower = punct_text_input_normalization::normalize(bytes, "lower");
    EXPECT_EQ(lower, std::string("i\0", 2) + "�a�");
    EXPECT_EQ(Utf8FromNSString(NSStringFromUtf8(lower)), lower);
  }
}

TEST(TextBridgeUtf8, MalformedBufferReadsKeepOneUnitPerInvalidByte) {
  @autoreleasepool {
    const std::string text = "😀\xf0\x9f\x98";
    NSString *slice = TxtStringFromUtf8(text);
    EXPECT_EQ(slice.length, 5u);
    EXPECT_EQ(Utf8FromNSString(slice), "😀���");
    EXPECT_EQ(Utf8FromNSString(NSStringFromUtf8(text)), "😀�");  // Generic BPE token.
  }
}

TEST(TextBridgeUtf8, OfflineBufferRoundTripIncludesTheSuffixAfterNul) {
  @autoreleasepool {
    const std::string text = std::string("A\0", 2) + "😀B";
    std::string id, error, slice;
    ASSERT_TRUE(txt_create_offline_from_text(Utf8FromNSString(NSStringFromUtf8(text)),
                                             "", "", "", &id, &error));
    EXPECT_TRUE(txt_copy_offline_text_utf16_slice(id, 0, 5, &slice, &error));
    EXPECT_EQ(Utf8FromNSString(TxtStringFromUtf8(slice)), text);
    txt_release_buffer(id);
  }
}
