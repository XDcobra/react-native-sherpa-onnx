#include "ImageRegistryInit.h"
#include "codec/CodecCatalog.h"

#include <algorithm>
#include <gtest/gtest.h>

TEST(ImageRegistryInit, FirstRasterizationHasImageCodecsBeforeAnyImageBufferCall) {
  @autoreleasepool {
    using namespace sherpa_onnx::codec;
    auto& catalog = CodecCatalog::Instance();
    // The entry point used by PDF and Document before they create image slots.
    sherpa_onnx::image::EnsureImageRegistryInit();
    for (const char* name : {"jpeg", "png", "webp", "gif", "bmp", "heic"}) {
      const auto providers = catalog.Find(Media::Image, Direction::Decode, name);
      EXPECT_TRUE(std::any_of(providers.begin(), providers.end(), [](const Provider* p) {
        return p->name == "ImageIO" && p->rank == 0;
      })) << name;
    }
    const auto count = catalog.All().size();
    sherpa_onnx::image::EnsureImageRegistryInit();
    EXPECT_EQ(catalog.All().size(), count);
  }
}
