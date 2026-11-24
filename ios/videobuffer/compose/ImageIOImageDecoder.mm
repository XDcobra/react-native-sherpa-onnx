#include "ImageIOImageDecoder.h"

#import <CoreGraphics/CoreGraphics.h>
#import <Foundation/Foundation.h>
#import <ImageIO/ImageIO.h>
#import <TargetConditionals.h>
#import <VideoToolbox/VideoToolbox.h>

#include "compose/DecoderBudget.h"

#include <algorithm>

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

Status Fail(const std::string& path, const std::string& why) {
  return Status::Fail(kErrInvalidArgument, "image " + path + ": " + why);
}

}  // namespace

Status DecodeImageWithImageIO(const std::string& path, int maxSide, DecodedImage* out) {
  @autoreleasepool {
    NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
    CGImageSourceRef src = CGImageSourceCreateWithURL((__bridge CFURLRef)url, nullptr);
    if (src == nullptr) return Fail(path, "cannot open");
    NSDictionary* props =
        (__bridge_transfer NSDictionary*)CGImageSourceCopyPropertiesAtIndex(src, 0, nullptr);
    const int pw = [props[(NSString*)kCGImagePropertyPixelWidth] intValue];
    const int ph = [props[(NSString*)kCGImagePropertyPixelHeight] intValue];
    if (pw <= 0 || ph <= 0) {
      CFRelease(src);
      return Fail(path, "cannot decode (no picture)");
    }
    const int longest = std::max(pw, ph);
    const int target = maxSide > 0 ? std::min(maxSide, longest) : longest;
    // The thumbnail path applies the EXIF orientation and scales while decoding.
    NSDictionary* opts = @{
      (NSString*)kCGImageSourceCreateThumbnailFromImageAlways : @YES,
      (NSString*)kCGImageSourceCreateThumbnailWithTransform : @YES,
      (NSString*)kCGImageSourceShouldCacheImmediately : @YES,
      (NSString*)kCGImageSourceThumbnailMaxPixelSize : @(target),
    };
    CGImageRef img = CGImageSourceCreateThumbnailAtIndex(src, 0, (__bridge CFDictionaryRef)opts);
    CFRelease(src);
    if (img == nullptr) return Fail(path, "cannot decode");
    const int w = static_cast<int>(CGImageGetWidth(img));
    const int h = static_cast<int>(CGImageGetHeight(img));
    out->width = w;
    out->height = h;
    out->rgba.assign(static_cast<size_t>(w) * h * 4, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGContextRef ctx = CGBitmapContextCreate(
        out->rgba.data(), w, h, 8, static_cast<size_t>(w) * 4, cs,
        kCGImageAlphaPremultipliedLast | kCGBitmapByteOrder32Big);
    CGColorSpaceRelease(cs);
    if (ctx == nullptr) {
      CGImageRelease(img);
      return Fail(path, "no bitmap context");
    }
    CGContextSetBlendMode(ctx, kCGBlendModeCopy);
    CGContextSetInterpolationQuality(ctx, kCGInterpolationHigh);
    // CoreGraphics' origin is bottom-left, the bitmap's row 0 is the top row:
    // drawing the image into the full rect puts its top row at row 0.
    CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), img);
    CGContextRelease(ctx);
    CGImageRelease(img);
    out->decoder = "ImageIO";
    return Status::Ok();
  }
}

void RegisterImageIODecoder() { RegisterImageDecoder(DecodeImageWithImageIO); }

void RegisterAppleDecoderBudget(uint64_t physicalMemoryBytes) {
  DecoderBudget::Instance().SetDevice(static_cast<int64_t>(physicalMemoryBytes), 0);
  const uint64_t gb = 1ULL << 30;
  const double units = physicalMemoryBytes <= 3 * gb ? 4 : physicalMemoryBytes <= 6 * gb ? 6 : 8;
  DecoderBudget::Instance().SetHardwareCapacity([units](const DecodeStream& s) {
    HardwareDecodeCapacity c;
    CMVideoCodecType type = 0;
    if (s.codec == "h264") type = kCMVideoCodecType_H264;
    if (s.codec == "hevc") type = kCMVideoCodecType_HEVC;
    if (type == 0) return c;
#if TARGET_OS_SIMULATOR
    // The simulator decodes with VideoToolbox in software on the host
    // (`VTIsHardwareDecodeSupported` says no): its sessions take the table's
    // place, not the FFmpeg count, which would hold two 720p videos.
    c.source = "simulator-table";
#else
    if (!VTIsHardwareDecodeSupported(type)) return c;
    c.source = "ram-table";
#endif
    c.present = true;
    c.instances = 16;
    const double px = std::max(1.0, static_cast<double>(s.width) * s.height);
    c.fps = units * 30.0 * (1920.0 * 1080.0) / px;
    return c;
  });
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
