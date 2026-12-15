#pragma once

#import <Foundation/Foundation.h>

namespace sherpa_onnx::image {

struct RgbFrame;

// All entry points share the same cache, orphan sweep, codec catalog and HEIC decoder.
void EnsureImageRegistryInit();
bool DecodeHeicToRgb(NSData *data, int maxSide, RgbFrame &out, NSString **errOut);

}  // namespace sherpa_onnx::image
