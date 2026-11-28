// The VideoToolbox decoder's OS gate: a software decode on an OS without it is
// "decoder unavailable" (reason os-too-old), not "software decoder disabled"
// (that code means the build or the user switched software decoding off).
#include "VideoTypes.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

TEST(VtOsGate, OsTooOldIsDecoderUnavailable) {
  const Status st = VtSoftwareDecodeOsGate(false, "h264");
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderUnavailable);
  EXPECT_NE(st.errorCode, kErrSwDecoderDisabled);
  // The reason first, then the provider, the codec and the OS it needs.
  EXPECT_EQ(st.errorMessage, "os-too-old: vt.sw h264 decode needs iOS 17.0");
}

TEST(VtOsGate, SoftwareEncodeNeedsIos174) {
  const Status st = VtSoftwareEncodeOsGate(false, "hevc");
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrEncoderUnavailable);
  EXPECT_EQ(st.errorMessage, "os-too-old: vt.sw hevc encode needs iOS 17.4");
}

TEST(VtOsGate, SupportedOsPasses) {
  EXPECT_TRUE(VtSoftwareDecodeOsGate(true, "h264").ok);
  EXPECT_TRUE(VtSoftwareEncodeOsGate(true, "h264").ok);
}
