#import "OfflineImageBufferFrameView.h"

#include "ImageFrameEncoder.h"
#include "ImageRegistry.h"

#include <atomic>
#include "ImageRegistryInit.h"
#include "SoObjC.h"
#include <vector>

@implementation OfflineImageBufferFrameView {
  std::atomic<uint64_t> _reloadGeneration;
}

- (instancetype)initWithFrame:(CGRect)frame {
  if (self = [super initWithFrame:frame]) {
    _frameIndex = 0;
    _maxSide = 0;
    _reloadGeneration.store(0);
    self.contentMode = UIViewContentModeScaleAspectFit;
    self.clipsToBounds = YES;
  }
  return self;
}

- (void)setBufferId:(NSString *)bufferId {
  if (_bufferId == bufferId || [_bufferId isEqualToString:bufferId]) {
    return;
  }
  _bufferId = [bufferId copy];
  [self reloadFrame];
}

- (void)setFrameIndex:(NSInteger)frameIndex {
  NSInteger next = MAX(0, frameIndex);
  if (_frameIndex == next) {
    return;
  }
  _frameIndex = next;
  [self reloadFrame];
}

- (void)setMaxSide:(NSInteger)maxSide {
  if (_maxSide == maxSide) {
    return;
  }
  _maxSide = maxSide;
  [self reloadFrame];
}

- (void)setResizeMode:(NSString *)resizeMode {
  _resizeMode = [resizeMode copy];
  NSString *mode = [resizeMode lowercaseString];
  if ([mode isEqualToString:@"cover"]) {
    self.contentMode = UIViewContentModeScaleAspectFill;
  } else if ([mode isEqualToString:@"stretch"]) {
    self.contentMode = UIViewContentModeScaleToFill;
  } else {
    self.contentMode = UIViewContentModeScaleAspectFit;
  }
}

- (void)reloadFrame {
  if (_bufferId.length == 0) {
    self.image = nil;
    return;
  }

  const uint64_t gen = _reloadGeneration.fetch_add(1) + 1;
  NSString *bufferId = [_bufferId copy];
  const int frameIndex = (int)_frameIndex;
  const int maxSide = (int)_maxSide;

  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    @try {
    sherpa_onnx::image::EnsureImageRegistryInit();
    const auto id = Utf8FromNSString(bufferId);

    // Ensure off the main thread so PDFium never blocks UI.
    (void)sherpa_onnx::image::ImageRegistry::Instance().EnsureFrame(
        id, frameIndex);

    sherpa_onnx::image::RgbFrame scratch;
    const uint8_t *rgb = nullptr;
    int width = 0;
    int height = 0;
    sherpa_onnx::image::ImageRegistry::FramePin pin;
    if (!sherpa_onnx::image::ResolveFrameRgb(id, frameIndex, maxSide,
                                              scratch, &rgb, &width, &height, &pin) ||
        !rgb || width <= 0 || height <= 0) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (gen != self->_reloadGeneration.load()) {
          return;
        }
        self.image = nil;
      });
      return;
    }

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> rgba(pixelCount * 4u);
    for (size_t i = 0; i < pixelCount; ++i) {
      rgba[i * 4u + 0] = rgb[i * 3u + 0];
      rgba[i * 4u + 1] = rgb[i * 3u + 1];
      rgba[i * 4u + 2] = rgb[i * 3u + 2];
      rgba[i * 4u + 3] = 255;
    }

    CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(
        rgba.data(), width, height, 8, width * 4, colorSpace,
        kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(colorSpace);
    if (!ctx) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (gen != self->_reloadGeneration.load()) {
          return;
        }
        self.image = nil;
      });
      return;
    }
    CGImageRef cgImage = CGBitmapContextCreateImage(ctx);
    CGContextRelease(ctx);
    if (!cgImage) {
      dispatch_async(dispatch_get_main_queue(), ^{
        if (gen != self->_reloadGeneration.load()) {
          return;
        }
        self.image = nil;
      });
      return;
    }
    UIImage *image = [UIImage imageWithCGImage:cgImage
                                         scale:1.0
                                   orientation:UIImageOrientationUp];
    CGImageRelease(cgImage);

    dispatch_async(dispatch_get_main_queue(), ^{
      if (gen != self->_reloadGeneration.load()) {
        return;
      }
      self.image = image;
    });
    } @catch (NSException *exception) {
      NSLog(@"Image frame load failed: %@", exception.reason);
    } @catch (...) {
      NSLog(@"Image frame load failed: %@", SoCaughtExceptionMessage(@"Unexpected native error"));
    }
  });
}

@end
