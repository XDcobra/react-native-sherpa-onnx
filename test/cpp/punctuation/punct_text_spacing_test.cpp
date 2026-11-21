#include "punct-text-spacing.h"

#include <gtest/gtest.h>

using sherpaonnx::punct_text::CloseFinalSentence;
using sherpaonnx::punct_text::RestoreInputWordBreaks;

TEST(PunctTextSpacing, PutsWordBreaksBackAfterMarks) {
  EXPECT_EQ(RestoreInputWordBreaks("going to be honest it is fine",
                                   "going?to be honest!it is fine."),
            "going? to be honest! it is fine.");
  EXPECT_EQ(RestoreInputWordBreaks("a sentence next sentence", "a sentence.next sentence."),
            "a sentence. next sentence.");
}

TEST(PunctTextSpacing, KeepsNumbersLinksAndChinese) {
  EXPECT_EQ(RestoreInputWordBreaks("it costs 3.5", "it costs 3.5."), "it costs 3.5.");
  EXPECT_EQ(RestoreInputWordBreaks("see www.a.org", "see www.a.org."), "see www.a.org.");
  EXPECT_EQ(RestoreInputWordBreaks("今天 很好", "今天，很好。"), "今天，很好。");
}

TEST(PunctTextSpacing, LeavesOutputAloneWhenTheModelChangedAWord) {
  EXPECT_EQ(RestoreInputWordBreaks("hello world", "hello,word."), "hello,word.");
}

TEST(PunctTextSpacing, ComparesAsciiWithoutCase) {
  EXPECT_EQ(RestoreInputWordBreaks("hello world", "Hello,World."), "Hello, World.");
}

TEST(PunctTextSpacing, CloseFinalSentenceAddsAFullStopToAnOpenEnd) {
  // The streaming CNN-BiLSTM model output for "... i want to go running".
  EXPECT_EQ(CloseFinalSentence("How are you doing today? I want to go running"),
            "How are you doing today? I want to go running.");
  EXPECT_EQ(CloseFinalSentence("What time is it"), "What time is it.");
  EXPECT_EQ(CloseFinalSentence("it costs 3"), "it costs 3.");
  EXPECT_EQ(CloseFinalSentence("go running  "), "go running.  ");
}

TEST(PunctTextSpacing, CloseFinalSentenceTurnsATrailingPauseIntoAFullStop) {
  EXPECT_EQ(CloseFinalSentence("and then,"), "and then.");
  EXPECT_EQ(CloseFinalSentence("and then ;"), "and then.");
  EXPECT_EQ(CloseFinalSentence("今天很好，"), "今天很好。");
}

TEST(PunctTextSpacing, CloseFinalSentenceKeepsAClosedEnd) {
  EXPECT_EQ(CloseFinalSentence("Done."), "Done.");
  EXPECT_EQ(CloseFinalSentence("Really?"), "Really?");
  EXPECT_EQ(CloseFinalSentence("Stop!"), "Stop!");
  EXPECT_EQ(CloseFinalSentence("He said \"go.\""), "He said \"go.\"");
  EXPECT_EQ(CloseFinalSentence("(see above.)"), "(see above.)");
  EXPECT_EQ(CloseFinalSentence("wait…"), "wait…");
  EXPECT_EQ(CloseFinalSentence("今天很好。"), "今天很好。");
}

TEST(PunctTextSpacing, CloseFinalSentenceHandlesChineseEmptyAndQuotes) {
  EXPECT_EQ(CloseFinalSentence("今天很好"), "今天很好。");
  EXPECT_EQ(CloseFinalSentence(""), "");
  EXPECT_EQ(CloseFinalSentence("   "), "   ");
  EXPECT_EQ(CloseFinalSentence("he said \"go running\""), "he said \"go running\".");
}
