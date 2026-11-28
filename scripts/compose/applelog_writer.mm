// Writes an Apple-Log-tagged HEVC Main10 clip with VideoToolbox + AVAssetWriter
// (macOS 27 host), from a raw yuv420p10le frame of Apple Log signal values, so
// the container signalling of Apple's log transfer function can be inspected.
// usage: applelog_writer <in.yuv> <width> <height> <out.mov> [transfer: 709|2020|hlg|none]
#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>
#import <VideoToolbox/VideoToolbox.h>

#include <cstdio>
#include <cstring>
#include <vector>

static NSMutableArray* gSamples;

static void Out(void*, void*, OSStatus st, VTEncodeInfoFlags, CMSampleBufferRef sb) {
  if (st != noErr || sb == nullptr) {
    fprintf(stderr, "encode error %d\n", (int)st);
    return;
  }
  [gSamples addObject:(__bridge id)sb];
}

int main(int argc, char** argv) {
  @autoreleasepool {
    if (argc < 5) {
      fprintf(stderr, "usage\n");
      return 2;
    }
    const int W = atoi(argv[2]), H = atoi(argv[3]);
    const char* tf = argc > 5 ? argv[5] : "2020";
    FILE* f = fopen(argv[1], "rb");
    std::vector<uint16_t> yuv(W * H * 3 / 2);
    fread(yuv.data(), 2, yuv.size(), f);
    fclose(f);
    gSamples = [NSMutableArray new];
    CFStringRef transfer = strcmp(tf, "709") == 0    ? kCVImageBufferTransferFunction_ITU_R_709_2
                           : strcmp(tf, "hlg") == 0  ? kCVImageBufferTransferFunction_ITU_R_2100_HLG
                           : strcmp(tf, "none") == 0 ? nullptr
                                                     : kCVImageBufferTransferFunction_ITU_R_2020;
    NSDictionary* attrs = @{
      (id)kCVPixelBufferPixelFormatTypeKey : @(kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange),
      (id)kCVPixelBufferWidthKey : @(W),
      (id)kCVPixelBufferHeightKey : @(H),
      (id)kCVPixelBufferIOSurfacePropertiesKey : @{}
    };
    VTCompressionSessionRef s = nullptr;
    OSStatus st = VTCompressionSessionCreate(nullptr, W, H, kCMVideoCodecType_HEVC, nullptr,
                                             (__bridge CFDictionaryRef)attrs, nullptr, Out, nullptr, &s);
    if (st) { fprintf(stderr, "create %d\n", (int)st); return 1; }
    VTSessionSetProperty(s, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main10_AutoLevel);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_ColorPrimaries, kCVImageBufferColorPrimaries_ITU_R_2020);
    if (transfer) VTSessionSetProperty(s, kVTCompressionPropertyKey_TransferFunction, transfer);
    VTSessionSetProperty(s, kVTCompressionPropertyKey_YCbCrMatrix, kCVImageBufferYCbCrMatrix_ITU_R_2020);
    if (@available(macOS 27.0, *)) {
      st = VTSessionSetProperty(s, kVTCompressionPropertyKey_LogTransferFunction,
                                kCVImageBufferLogTransferFunction_AppleLog);
      fprintf(stderr, "set LogTransferFunction: %d\n", (int)st);
    }
    for (int i = 0; i < 10; ++i) {
      CVPixelBufferRef pb = nullptr;
      CVPixelBufferCreate(nullptr, W, H, kCVPixelFormatType_420YpCbCr10BiPlanarVideoRange,
                          (__bridge CFDictionaryRef)attrs, &pb);
      CVPixelBufferLockBaseAddress(pb, 0);
      uint8_t* yp = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pb, 0);
      size_t ys = CVPixelBufferGetBytesPerRowOfPlane(pb, 0);
      for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) ((uint16_t*)(yp + y * ys))[x] = yuv[y * W + x] << 6;
      uint8_t* cp = (uint8_t*)CVPixelBufferGetBaseAddressOfPlane(pb, 1);
      size_t cs = CVPixelBufferGetBytesPerRowOfPlane(pb, 1);
      const uint16_t* u = yuv.data() + W * H;
      const uint16_t* v = u + (W / 2) * (H / 2);
      for (int y = 0; y < H / 2; ++y)
        for (int x = 0; x < W / 2; ++x) {
          ((uint16_t*)(cp + y * cs))[2 * x] = u[y * (W / 2) + x] << 6;
          ((uint16_t*)(cp + y * cs))[2 * x + 1] = v[y * (W / 2) + x] << 6;
        }
      CVPixelBufferUnlockBaseAddress(pb, 0);
      CVBufferSetAttachment(pb, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
      if (transfer) CVBufferSetAttachment(pb, kCVImageBufferTransferFunctionKey, transfer, kCVAttachmentMode_ShouldPropagate);
      CVBufferSetAttachment(pb, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_2020, kCVAttachmentMode_ShouldPropagate);
      CVBufferSetAttachment(pb, kCVImageBufferLogTransferFunctionKey, kCVImageBufferLogTransferFunction_AppleLog, kCVAttachmentMode_ShouldPropagate);
      st = VTCompressionSessionEncodeFrame(s, pb, CMTimeMake(i, 30), CMTimeMake(1, 30), nullptr, nullptr, nullptr);
      if (st) fprintf(stderr, "frame %d: %d\n", i, (int)st);
      CVPixelBufferRelease(pb);
    }
    VTCompressionSessionCompleteFrames(s, kCMTimeInvalid);
    if (gSamples.count == 0) { fprintf(stderr, "no samples\n"); return 1; }
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription((__bridge CMSampleBufferRef)gSamples[0]);
    NSLog(@"extensions: %@", (__bridge NSDictionary*)CMFormatDescriptionGetExtensions(fd));
    NSURL* url = [NSURL fileURLWithPath:@(argv[4])];
    [[NSFileManager defaultManager] removeItemAtURL:url error:nil];
    NSError* err = nil;
    NSString* type = [@(argv[4]) hasSuffix:@".mp4"] ? AVFileTypeMPEG4 : AVFileTypeQuickTimeMovie;
    AVAssetWriter* w = [AVAssetWriter assetWriterWithURL:url fileType:type error:&err];
    AVAssetWriterInput* in = [AVAssetWriterInput assetWriterInputWithMediaType:AVMediaTypeVideo outputSettings:nil sourceFormatHint:fd];
    [w addInput:in];
    [w startWriting];
    [w startSessionAtSourceTime:kCMTimeZero];
    for (id sb in gSamples) {
      while (!in.readyForMoreMediaData) [NSThread sleepForTimeInterval:0.01];
      [in appendSampleBuffer:(__bridge CMSampleBufferRef)sb];
    }
    [in markAsFinished];
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [w finishWritingWithCompletionHandler:^{ dispatch_semaphore_signal(done); }];
    dispatch_semaphore_wait(done, DISPATCH_TIME_FOREVER);
    fprintf(stderr, "writer status %ld %s\n", (long)w.status, w.error ? w.error.description.UTF8String : "");
    // Read it back: what AVFoundation reports.
    AVURLAsset* a = [AVURLAsset URLAssetWithURL:url options:nil];
    dispatch_semaphore_t got = dispatch_semaphore_create(0);
    [a loadTracksWithMediaType:AVMediaTypeVideo completionHandler:^(NSArray<AVAssetTrack*>* tracks, NSError*) {
      AVAssetTrack* t = tracks.firstObject;
      [t loadValuesAsynchronouslyForKeys:@[ @"formatDescriptions" ] completionHandler:^{
        CMFormatDescriptionRef d = (__bridge CMFormatDescriptionRef)t.formatDescriptions.firstObject;
        NSLog(@"read back: %@", (__bridge NSDictionary*)CMFormatDescriptionGetExtensions(d));
        dispatch_semaphore_signal(got);
      }];
    }];
    dispatch_semaphore_wait(got, DISPATCH_TIME_FOREVER);
    VTCompressionSessionInvalidate(s);
  }
  return 0;
}
