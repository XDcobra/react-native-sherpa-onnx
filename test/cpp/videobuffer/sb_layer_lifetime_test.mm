#import <AVFoundation/AVFoundation.h>

#include <gtest/gtest.h>

#include <memory>

#include "DecodedSampleBufferRenderer.h"
#include "SampleBufferVideoRenderer.h"

using namespace sherpa_onnx::video::preview;

// The view owns its display layer and can go away (main thread) while a
// player release flushes the renderer from another thread. A renderer that
// only borrowed the pointer then retained freed memory in Flush (a crash in
// objc_retain on iOS). Each renderer must hold its own reference to the layer
// for as long as it can flush it, and let go of it afterwards.
namespace {

CFIndex Retains(AVSampleBufferDisplayLayer* layer) {
  return CFGetRetainCount((__bridge CFTypeRef)layer);
}

template <typename Renderer>
void ExpectRendererHoldsItsLayer() {
  AVSampleBufferDisplayLayer* layer = [[AVSampleBufferDisplayLayer alloc] init];
  const CFIndex before = Retains(layer);
  auto r = std::make_unique<Renderer>();
  r->SetLayer((__bridge void*)layer);
  EXPECT_EQ(Retains(layer), before + 1) << "renderer did not retain its layer";
  r->Flush(1);
  r->Close();
  r.reset();
  EXPECT_EQ(Retains(layer), before) << "renderer leaked its layer";
}

}  // namespace

TEST(SampleBufferLayerLifetime, HardwareRendererHoldsItsLayer) {
  ExpectRendererHoldsItsLayer<SampleBufferVideoRenderer>();
}

TEST(SampleBufferLayerLifetime, SoftwareRendererHoldsItsLayer) {
  ExpectRendererHoldsItsLayer<DecodedSampleBufferRenderer>();
}

TEST(SampleBufferLayerLifetime, ReplacingTheLayerReleasesTheOldOne) {
  AVSampleBufferDisplayLayer* a = [[AVSampleBufferDisplayLayer alloc] init];
  AVSampleBufferDisplayLayer* b = [[AVSampleBufferDisplayLayer alloc] init];
  const CFIndex aBefore = Retains(a);
  auto r = std::make_unique<DecodedSampleBufferRenderer>();
  r->SetLayer((__bridge void*)a);
  r->SetLayer((__bridge void*)b);
  EXPECT_EQ(Retains(a), aBefore);
  r->SetLayer(nullptr);
}
