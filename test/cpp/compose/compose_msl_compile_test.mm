// The generated MSL compiles with the system Metal compiler and exposes its
// entry point (no rendering; the Metal golden tests come with the G2
// backend). Skipped where the host has no Metal device.

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>

#include "compose/shaders/generated/ShaderSources.h"

#include <gtest/gtest.h>

using namespace sherpa_onnx::video::compose::shaders;

TEST(ComposeMsl, GeneratedShadersCompile) {
  @autoreleasepool {
    id<MTLDevice> device = MTLCreateSystemDefaultDevice();
    if (device == nil) {
      GTEST_SKIP() << "no Metal device";
    }
    for (const ShaderSource* s : kAll) {
      NSError* error = nil;
      MTLCompileOptions* options = [MTLCompileOptions new];
      options.languageVersion = MTLLanguageVersion2_1;
      id<MTLLibrary> lib = [device newLibraryWithSource:@(s->msl) options:options error:&error];
      ASSERT_NE(lib, nil) << s->name << "." << s->stage << ": "
                          << (error ? error.localizedDescription.UTF8String : "");
      id<MTLFunction> fn = [lib newFunctionWithName:@(s->mslEntry)];
      EXPECT_NE(fn, nil) << s->mslEntry;
      if (fn != nil) {
        EXPECT_EQ(fn.functionType, std::string(s->stage) == "vert" ? MTLFunctionTypeVertex
                                                                    : MTLFunctionTypeFragment)
            << s->mslEntry;
      }
    }
  }
}
