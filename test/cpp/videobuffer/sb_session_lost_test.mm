#import <AVFoundation/AVFoundation.h>

#include <gtest/gtest.h>

#include <memory>

#include "DecodedSampleBufferRenderer.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

// VideoToolbox invalidates a decoder's session while the app is in the background and the
// next packet comes back as "invalid-session". The software-tier preview used to drop the
// packet and go on feeding a dead decoder (a frozen picture without an error). It must open
// the decoder again and tell the player (which cannot be told from inside Submit: that is
// the feeder's stack), and a decoder that cannot be opened again must keep failing.
namespace {

class LostSessionDecoder : public DecoderBackend {
 public:
  Status Configure(const VideoTrackInfo&) override {
    ++configured;
    if (failReopen && configured > 1) return Status::Fail(kErrDecoderUnavailable, "VT session");
    return Status::Ok();
  }
  Status Submit(const EncodedPacket&) override {
    ++submitted;
    // The first session is lost; the one opened again works (and shows nothing here).
    if (configured < 2) return Status::Fail(kDecoderSessionLostCode, "vt session");
    return Status::Ok();
  }
  Status Flush() override { return Status::Ok(); }
  bool Receive(DecodedRawFrame*) override { return false; }
  void Close() override { ++closed; }
  int submitCount() const override { return submitted; }
  int flushCount() const override { return 0; }

  bool failReopen = false;
  int configured = 0;
  int closed = 0;
  int submitted = 0;
};

VideoTrackInfo Track() {
  VideoTrackInfo t;
  t.codedWidth = 64;
  t.codedHeight = 48;
  return t;
}

struct Rig {
  AVSampleBufferDisplayLayer* layer = [[AVSampleBufferDisplayLayer alloc] init];
  std::shared_ptr<LostSessionDecoder> dec = std::make_shared<LostSessionDecoder>();
  DecodedSampleBufferRenderer r;
  Rig() {
    r.SetLayer((__bridge void*)layer);
    r.SetDecoder(dec);
  }
};

}  // namespace

TEST(DecodedRendererSessionLoss, OpensTheDecoderAgainAndLeavesTheReportForThePlayer) {
  Rig rig;
  ASSERT_TRUE(rig.r.Configure(Track()).ok);
  int callbacks = 0;
  rig.r.onFailed = [&](Status) { ++callbacks; };

  EncodedPacket pkt;
  const Status st = rig.r.Submit(pkt, true, 1);
  EXPECT_FALSE(st.ok);
  EXPECT_EQ(st.errorCode, kErrDecodeFailed);
  EXPECT_EQ(rig.dec->closed, 1);      // the dead session was closed
  EXPECT_EQ(rig.dec->configured, 2);  // and one opened again
  // Nothing is reported from inside Submit (it runs on the feeder's stack) ...
  EXPECT_EQ(callbacks, 0);
  // ... the player asks for it once the feeder returned.
  Status reported;
  ASSERT_TRUE(rig.r.TakeFailure(&reported));
  EXPECT_EQ(reported.errorCode, kErrDecodeFailed);
  EXPECT_NE(reported.errorMessage.find("session was lost"), std::string::npos)
      << reported.errorMessage;
  EXPECT_FALSE(rig.r.TakeFailure(&reported));

  // The decoder that was opened again takes the next packet.
  EXPECT_TRUE(rig.r.Submit(pkt, true, 1).ok);
  EXPECT_FALSE(rig.r.TakeFailure(&reported));
  rig.r.Close();
}

TEST(DecodedRendererSessionLoss, ADecoderThatCannotBeOpenedAgainKeepsFailing) {
  Rig rig;
  rig.dec->failReopen = true;
  ASSERT_TRUE(rig.r.Configure(Track()).ok);
  EncodedPacket pkt;
  Status reported;
  EXPECT_FALSE(rig.r.Submit(pkt, true, 1).ok);
  ASSERT_TRUE(rig.r.TakeFailure(&reported));
  EXPECT_NE(reported.errorMessage.find("could not be opened again"), std::string::npos);
  // The feeder drops a packet whose submit failed and tries the next one: each one is
  // reported again (not silently dropped), so the player runs into its error.
  EXPECT_FALSE(rig.r.Submit(pkt, true, 1).ok);
  EXPECT_TRUE(rig.r.TakeFailure(&reported));
  EXPECT_EQ(reported.errorCode, kErrDecodeFailed);
  rig.r.Close();
}

TEST(DecodedRendererSessionLoss, OtherFailuresAreNotSessionLosses) {
  class Broken : public LostSessionDecoder {
   public:
    Status Submit(const EncodedPacket&) override {
      return Status::Fail(kErrDecodeFailed, "bad packet");
    }
  };
  AVSampleBufferDisplayLayer* layer = [[AVSampleBufferDisplayLayer alloc] init];
  auto dec = std::make_shared<Broken>();
  DecodedSampleBufferRenderer r;
  r.SetLayer((__bridge void*)layer);
  r.SetDecoder(dec);
  ASSERT_TRUE(r.Configure(Track()).ok);
  EncodedPacket pkt;
  Status reported;
  EXPECT_FALSE(r.Submit(pkt, true, 1).ok);
  EXPECT_FALSE(r.TakeFailure(&reported));
  EXPECT_EQ(dec->configured, 1);  // not reopened
  r.Close();
}
