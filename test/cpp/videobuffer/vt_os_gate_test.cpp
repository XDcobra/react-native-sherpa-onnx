// The VideoToolbox decoder's OS gate: a software decode on an OS without it is
// "decoder unavailable" (reason os-too-old), not "software decoder disabled"
// (that code means the build or the user switched software decoding off).
#include "VideoTypes.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video;

TEST(VtOsGate, OsTooOldIsDecoderUnavailable) {
  const Status st = VtSoftwareDecodeOsGate(false);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecoderUnavailable);
  EXPECT_NE(st.errorCode, kErrSwDecoderDisabled);
  EXPECT_EQ(st.errorMessage, "os-too-old");
}

TEST(VtOsGate, SupportedOsPasses) {
  EXPECT_TRUE(VtSoftwareDecodeOsGate(true).ok);
}
