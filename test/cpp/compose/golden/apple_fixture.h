#pragma once
// Apple fixtures for the compositor tests (G3 goldens, G4 encode tests): every
// video sample of a file read with AVAssetReader passthrough, as a demuxer
// would hand them, with the track's description. Objective-C++ only.

#import <AVFoundation/AVFoundation.h>
#import <CoreMedia/CoreMedia.h>
#import <CoreVideo/CoreVideo.h>

#include <algorithm>
#include <string>
#include <vector>

#include "VideoToolboxDecoder.h"
#include "decode/MemoryPacketSource.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace golden {

struct AppleFixture {
  MemoryPacketSource source;
  VideoTrackInfo track;
};

inline ColorMatrix MatrixOf(CFStringRef m, int height, int* code) {
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_709_2)) {
    *code = 1;
    return ColorMatrix::Bt709;
  }
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_2020)) {
    *code = 9;
    return ColorMatrix::Bt2020;
  }
  if (m != nullptr && CFEqual(m, kCVImageBufferYCbCrMatrix_ITU_R_601_4)) {
    *code = 6;
    return ColorMatrix::Bt601;
  }
  *code = 2;
  return InferColorMatrix(height, ColorMatrix::Bt601, false);
}

/** Reads every video sample (decode order) of `path` with AVAssetReader passthrough. */
inline bool LoadApple(const std::string& path, AppleFixture* fx, std::string* err) {
  NSURL* url = [NSURL fileURLWithPath:[NSString stringWithUTF8String:path.c_str()]];
  AVURLAsset* asset = [AVURLAsset URLAssetWithURL:url options:nil];
  NSError* e = nil;
  AVAssetReader* reader = [AVAssetReader assetReaderWithAsset:asset error:&e];
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
  NSArray<AVAssetTrack*>* tracks = [asset tracksWithMediaType:AVMediaTypeVideo];
#pragma clang diagnostic pop
  if (reader == nil || tracks.count == 0) {
    *err = "no video track";
    return false;
  }
  AVAssetReaderTrackOutput* out = [AVAssetReaderTrackOutput assetReaderTrackOutputWithTrack:tracks[0]
                                                                            outputSettings:nil];
  [reader addOutput:out];
  if (![reader startReading]) {
    *err = "startReading";
    return false;
  }
  std::vector<EncodedPacket> packets;
  std::vector<SampleEntry> samples;
  VideoTrackInfo& t = fx->track;
  bool haveFormat = false;
  int64_t i = 0;
  while (CMSampleBufferRef sb = [out copyNextSampleBuffer]) {
    CMFormatDescriptionRef fd = CMSampleBufferGetFormatDescription(sb);
    if (!haveFormat && fd != nullptr) {
      haveFormat = true;
      const FourCharCode sub = CMFormatDescriptionGetMediaSubType(fd);
      t.codec = (sub == kCMVideoCodecType_HEVC || sub == 'hev1') ? VideoCodec::Hevc : VideoCodec::H264;
      const CMVideoDimensions dim = CMVideoFormatDescriptionGetDimensions(fd);
      t.codedWidth = t.displayWidth = dim.width;
      t.codedHeight = t.displayHeight = dim.height;
      auto atoms = static_cast<CFDictionaryRef>(CMFormatDescriptionGetExtension(
          fd, kCMFormatDescriptionExtension_SampleDescriptionExtensionAtoms));
      if (atoms != nullptr) {
        auto cfg = static_cast<CFDataRef>(
            CFDictionaryGetValue(atoms, t.codec == VideoCodec::Hevc ? CFSTR("hvcC") : CFSTR("avcC")));
        if (cfg != nullptr) {
          const uint8_t* b = CFDataGetBytePtr(cfg);
          t.codecConfig.assign(b, b + CFDataGetLength(cfg));
        }
      }
      auto matrix = static_cast<CFStringRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_YCbCrMatrix));
      int code = 2;
      t.matrix = MatrixOf(matrix, t.codedHeight, &code);
      t.color.matrix = code;
      auto full = static_cast<CFBooleanRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_FullRangeVideo));
      t.range = full != nullptr && CFBooleanGetValue(full) ? ColorRange::Full : ColorRange::Limited;
      auto bits = static_cast<CFNumberRef>(
          CMFormatDescriptionGetExtension(fd, kCMFormatDescriptionExtension_BitsPerComponent));
      int depth = 8;
      if (bits != nullptr) CFNumberGetValue(bits, kCFNumberIntType, &depth);
      t.bitDepth = depth > 8 ? 10 : 8;
      t.nominalFps = {30, 1};
    }
    CMBlockBufferRef bb = CMSampleBufferGetDataBuffer(sb);
    if (bb != nullptr) {
      EncodedPacket p;
      p.payload.resize(CMBlockBufferGetDataLength(bb));
      CMBlockBufferCopyDataBytes(bb, 0, p.payload.size(), p.payload.data());
      p.ptsUs = MicrosFromCMTime(CMSampleBufferGetPresentationTimeStamp(sb));
      p.dtsUs = i;
      CFArrayRef att = CMSampleBufferGetSampleAttachmentsArray(sb, false);
      bool sync = true;
      if (att != nullptr && CFArrayGetCount(att) > 0) {
        auto d = static_cast<CFDictionaryRef>(CFArrayGetValueAtIndex(att, 0));
        sync = !CFDictionaryContainsKey(d, kCMSampleAttachmentKey_NotSync);
      }
      p.flags = sync ? kSampleKey : 0;
      SampleEntry s;
      s.ptsUs = p.ptsUs;
      s.dtsUs = p.dtsUs;
      s.flags = p.flags;
      s.size = static_cast<uint32_t>(p.payload.size());
      samples.push_back(s);
      packets.push_back(std::move(p));
      ++i;
    }
    CFRelease(sb);
  }
  if (packets.empty() || t.codecConfig.empty()) {
    *err = "no samples / no parameter sets";
    return false;
  }
  // The 10-bit fixtures: HEVC Main10 (the format may not carry the depth).
  std::sort(samples.begin(), samples.end(),
            [](const SampleEntry& a, const SampleEntry& b) { return a.ptsUs < b.ptsUs; });
  fx->source.SetTrack(t);
  fx->source.SetPackets(std::move(packets));
  fx->source.mutableTimeline()->AssignImmutable(std::move(samples));
  return true;
}

}  // namespace golden
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
