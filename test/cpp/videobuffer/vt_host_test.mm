#import "VideoToolboxDecoder.h"

#include <gtest/gtest.h>

using sherpa_onnx::video::VideoCodec;
using sherpa_onnx::video::VideoToolboxDecoder;
using sherpa_onnx::video::VideoTrackInfo;

TEST(VideoToolbox, ConfigureWithoutAvccDoesNotCrash) {
  VideoToolboxDecoder dec;
  VideoTrackInfo track;
  track.codec = VideoCodec::H264;
  track.codedWidth = 16;
  track.codedHeight = 16;
  auto st = dec.Configure(track);
  EXPECT_FALSE(st.ok);
  EXPECT_FALSE(st.errorCode.empty());
  dec.Close();
}

TEST(VideoToolbox, HardwareHevcCheckDoesNotCrash) {
  VideoToolboxDecoder dec;
  VideoTrackInfo track;
  track.codec = VideoCodec::Hevc;
  track.codedWidth = 16;
  track.codedHeight = 16;
  auto st = dec.Configure(track);
  EXPECT_FALSE(st.errorCode.empty() || st.ok);
  dec.Close();
}

// Output timestamps go back to the timeline as exact microseconds. A round
// trip through floating-point seconds truncates e.g. 2033333 us to 2033332,
// which maps the frame to its predecessor (frame 61 of a 30 fps clip).
TEST(VideoToolbox, OutputPtsKeepsExactMicroseconds) {
  for (int64_t i = 0; i < 30 * 60 * 10; ++i) {
    const int64_t us = i * 1000000 / 30;
    EXPECT_EQ(sherpa_onnx::video::MicrosFromCMTime(CMTimeMake(us, 1000000)), us)
        << "frame " << i;
  }
  EXPECT_EQ(sherpa_onnx::video::MicrosFromCMTime(CMTimeMake(61, 30)), 2033333);
  EXPECT_EQ(sherpa_onnx::video::MicrosFromCMTime(CMTimeMake(1001, 30000)),
            33367);
  EXPECT_EQ(sherpa_onnx::video::MicrosFromCMTime(kCMTimeInvalid), 0);
}
