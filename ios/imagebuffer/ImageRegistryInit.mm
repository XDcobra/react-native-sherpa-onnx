#import "ImageRegistryInit.h"
#import <CoreGraphics/CoreGraphics.h>
#import <ImageIO/ImageIO.h>

#include "ImageRegistry.h"
#include "codec/CodecCatalog.h"
#include "decode/ImageDecoder.h"
#include "SoObjC.h"

#include <cmath>
#include <mutex>
#include <utility>
#include <vector>

namespace sherpa_onnx::image {

void EnsureImageRegistryInit() {
  static std::once_flag once;
  std::call_once(once, []() {
    NSString *cache = [NSTemporaryDirectory() stringByAppendingPathComponent:@"sherpa-image"];
    [[NSFileManager defaultManager] createDirectoryAtPath:cache
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nullptr];
    auto &reg = ImageRegistry::Instance();
    reg.SetCacheDir(Utf8FromNSString(cache));
    uint64_t ram = [[NSProcessInfo processInfo] physicalMemory];
    reg.ConfigureThreshold(ImageThresholdPlatform::Ios, ram);
    reg.SweepOrphanedTempFiles();
    {
      using sherpa_onnx::codec::CodecCatalog;
      using sherpa_onnx::codec::Direction;
      using sherpa_onnx::codec::Media;
      using sherpa_onnx::codec::Origin;
      using sherpa_onnx::codec::Provider;
      using sherpa_onnx::codec::Tier;
      for (const char *codec : {"jpeg", "png", "webp", "gif", "bmp", "heic"}) {
        Provider p;
        p.media = Media::Image;
        p.dir = Direction::Decode;
        p.codec = codec;
        p.tier = Tier::Hardware;
        p.origin = Origin::Platform;
        p.name = "ImageIO";
        p.rank = 0;
        CodecCatalog::Instance().Register(std::move(p));
      }
      CodecCatalog::Instance().SetRank("stb", 1);
    }
    ImageDecoder::SetPlatformHeicDecoder(
        [](const uint8_t *data, size_t size, const DecodeOptions &opts) {
          sherpa_onnx::image::DecodeResult r;
          r.format = sherpa_onnx::image::DecodeFormat::Heic;
          if (!data || size == 0) {
            r.ok = false;
            r.errorCode = "IMAGE_DECODE_FAILED";
            r.errorMessage = "empty image bytes";
            return r;
          }
          NSData *ns = [NSData dataWithBytes:data length:size];
          RgbFrame frame;
          NSString *err = nil;
          if (!DecodeHeicToRgb(ns, opts.maxSide, frame, &err)) {
            r.ok = false;
            r.errorCode = "IMAGE_FORMAT_UNSUPPORTED";
            r.errorMessage = err ? Utf8FromNSString(err) : "HEIC decode failed";
            return r;
          }
          r.ok = true;
          r.frame = std::move(frame);
          return r;
        });
  });
}

bool DecodeHeicToRgb(NSData *data, int maxSide, RgbFrame &out, NSString **errOut) {
  CGImageSourceRef src = CGImageSourceCreateWithData((__bridge CFDataRef)data, nullptr);
  if (!src) {
    if (errOut) *errOut = @"CGImageSourceCreateWithData failed";
    return false;
  }
  CGImageRef image = CGImageSourceCreateImageAtIndex(src, 0, nullptr);
  CFRelease(src);
  if (!image) {
    if (errOut) *errOut = @"CGImageSourceCreateImageAtIndex failed";
    return false;
  }

  size_t w = CGImageGetWidth(image);
  size_t h = CGImageGetHeight(image);
  if (maxSide > 0) {
    size_t longest = w > h ? w : h;
    if ((int)longest > maxSide) {
      double scale = (double)maxSide / (double)longest;
      size_t nw = (size_t)llround(w * scale);
      size_t nh = (size_t)llround(h * scale);
      if (nw < 1) nw = 1;
      if (nh < 1) nh = 1;
      CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
      CGContextRef ctx = CGBitmapContextCreate(
          nullptr, nw, nh, 8, nw * 4, cs,
          kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
      CGColorSpaceRelease(cs);
      if (!ctx) {
        CGImageRelease(image);
        if (errOut) *errOut = @"CGBitmapContextCreate failed";
        return false;
      }
      CGContextDrawImage(ctx, CGRectMake(0, 0, nw, nh), image);
      CGImageRelease(image);
      image = CGBitmapContextCreateImage(ctx);
      CGContextRelease(ctx);
      w = nw;
      h = nh;
      if (!image) {
        if (errOut) *errOut = @"scaled CGImage create failed";
        return false;
      }
    }
  }

  CGColorSpaceRef colorSpace = CGColorSpaceCreateDeviceRGB();
  std::vector<uint8_t> rgba(w * h * 4);
  CGContextRef ctx = CGBitmapContextCreate(
      rgba.data(), w, h, 8, w * 4, colorSpace,
      kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
  CGColorSpaceRelease(colorSpace);
  if (!ctx) {
    CGImageRelease(image);
    if (errOut) *errOut = @"RGBA context failed";
    return false;
  }
  CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
  CGContextRelease(ctx);
  CGImageRelease(image);

  out.width = (int)w;
  out.height = (int)h;
  out.rgb.resize(w * h * 3);
  for (size_t i = 0, j = 0; i < w * h; ++i, j += 3) {
    out.rgb[j] = rgba[i * 4];
    out.rgb[j + 1] = rgba[i * 4 + 1];
    out.rgb[j + 2] = rgba[i * 4 + 2];
  }
  return true;
}

}  // namespace sherpa_onnx::image
