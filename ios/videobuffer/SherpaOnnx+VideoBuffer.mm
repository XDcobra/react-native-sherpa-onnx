#import "SherpaOnnx.h"
#import "../lifecycle/SherpaOnnxPipelineControlQueue.h"
#import "../fileio/FileIOResolver.h"

#include "SoCancel.h"
#include "VideoImageBridge.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "demux/FfmpegProbe.h"
#include "mix/AudioMixer.h"
#include "encode/EncoderBackend.h"
#include "encode/HdrExportSupport.h"
#include "encode/VideoExportSession.h"
#include "compose/AppleGpuExport.h"
#include "compose/ImageIOImageDecoder.h"
#include "compose/DecoderBudget.h"
#include "encode/GpuExportVideo.h"
#include "audio/LiveAudioTap.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "AudioRegistry.h"
#include "PaFileIdentity.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecEvents.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecTypes.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"

#import "SherpaOnnx+VideoModule.h"
#import "VideoMemoryPressure.h"
#import "VideoExportBackground.h"
#import "VideoToolboxDecoder.h"
#import "VideoToolboxEncoder.h"

#import <AVFoundation/AVFoundation.h>
#import <VideoToolbox/VideoToolbox.h>

#include <atomic>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using sherpa_onnx::video::ImageBridgeRequest;
using sherpa_onnx::video::LiveIngest;
using sherpa_onnx::video::LiveIngestOptions;
using sherpa_onnx::video::LiveVideoOptions;
using sherpa_onnx::video::RegisterDecoderFactory;
using sherpa_onnx::video::SamplingMode;
using sherpa_onnx::video::SetVideoLogEnabled;
using sherpa_onnx::video::VideoBufferInfo;
using sherpa_onnx::video::VideoBufferState;
using sherpa_onnx::video::VideoKind;
using sherpa_onnx::video::VideoRegistry;
using sherpa_onnx::video::VideoToolboxDecoder;
using sherpa_onnx::video::VideoToolboxEncoder;

namespace {

SherpaOnnx *gVideoModule = nil;
std::mutex gLiveAudioTapMu;
std::unordered_map<std::string, std::unique_ptr<sherpa_onnx::video::LiveAudioTap>>
    gLiveAudioTaps;

void EnsureVideoInit() {
  static std::once_flag once;
  std::call_once(once, []() {
    NSString *cache =
        [NSTemporaryDirectory() stringByAppendingPathComponent:@"sherpa-video"];
    [[NSFileManager defaultManager] createDirectoryAtPath:cache
                              withIntermediateDirectories:YES
                                               attributes:nil
                                                    error:nil];
    auto &reg = VideoRegistry::Instance();
    reg.SetCacheDir([cache UTF8String]);
    uint64_t ram = [[NSProcessInfo processInfo] physicalMemory];
    reg.ConfigureRam(ram);
#if DEBUG
    SetVideoLogEnabled(true);
#endif
    RegisterDecoderFactory([]() {
      return std::unique_ptr<sherpa_onnx::video::DecoderBackend>(
          new VideoToolboxDecoder());
    });
    sherpa_onnx::video::RegisterEncoderFactory([]() {
      return std::unique_ptr<sherpa_onnx::video::EncoderBackend>(
          new VideoToolboxEncoder());
    });
    sherpa_onnx::video::SetNamedDecoderOpener([](const std::string& name) {
      const auto mode = name.find(".sw") != std::string::npos
                            ? VideoToolboxDecoder::Mode::Software
                            : VideoToolboxDecoder::Mode::Hardware;
      return std::unique_ptr<sherpa_onnx::video::DecoderBackend>(
          new VideoToolboxDecoder(mode));
    });
    sherpa_onnx::video::SetNamedEncoderOpener([](const std::string& name) {
      const auto mode = name.find(".sw") != std::string::npos
                            ? VideoToolboxEncoder::Mode::Software
                            : VideoToolboxEncoder::Mode::Hardware;
      return std::unique_ptr<sherpa_onnx::video::EncoderBackend>(
          new VideoToolboxEncoder(mode));
    });
    {
      using sherpa_onnx::codec::CodecCatalog;
      using sherpa_onnx::codec::Direction;
      using sherpa_onnx::codec::Media;
      using sherpa_onnx::codec::Origin;
      using sherpa_onnx::codec::Provider;
      using sherpa_onnx::codec::Reason;
      using sherpa_onnx::codec::Tier;
      const bool ios17 = @available(iOS 17.0, *);
      const bool ios174 = @available(iOS 17.4, *);
      auto add = [&](const char* name, const char* codec, Direction dir,
                     Tier tier, bool avail, Reason reason,
                     const char* minOs = "") {
        Provider p;
        p.media = Media::Video;
        p.dir = dir;
        p.codec = codec;
        p.tier = tier;
        p.origin = Origin::Platform;
        p.name = name;
        p.caps.maxW = 8192;
        p.caps.maxH = 8192;
        // VideoToolbox decodes 10-bit (HEVC Main10) and hands out 8-bit NV12.
        p.caps.maxBitDepth = 10;
        p.available = avail;
        p.unavailableReason = reason;
        p.minOs = minOs;
        CodecCatalog::Instance().Register(std::move(p));
      };
      for (const char* codec : {"h264", "hevc"}) {
        const CMVideoCodecType ctype = strcmp(codec, "hevc") == 0
                                           ? kCMVideoCodecType_HEVC
                                           : kCMVideoCodecType_H264;
        const bool hwDec = VTIsHardwareDecodeSupported(ctype);
        add("vt.hw", codec, Direction::Decode,
            ios17 ? Tier::Hardware : Tier::Unknown, hwDec,
            hwDec ? Reason::None : Reason::NotPresent);
        add("vt.sw", codec, Direction::Decode, Tier::Software, ios17,
            ios17 ? Reason::None : Reason::OsTooOld,
            sherpa_onnx::video::kVtSoftwareDecodeMinOs);
        add("vt.hw", codec, Direction::Encode,
            ios174 ? Tier::Hardware : Tier::Unknown, true, Reason::None);
        add("vt.sw", codec, Direction::Encode, Tier::Software, ios174,
            ios174 ? Reason::None : Reason::OsTooOld,
            sherpa_onnx::video::kVtSoftwareEncodeMinOs);
      }
    }
    // The export renders on the GPU compositor (G5): Metal, a device per export.
    sherpa_onnx::video::compose::RegisterAppleGpuExportPlatform();
    // E24: layer images through ImageIO, and the decoder budget's numbers.
    sherpa_onnx::video::compose::RegisterImageIODecoder();
    sherpa_onnx::video::compose::RegisterAppleDecoderBudget(ram);
    // No GPU work in the background: the export pauses while the app is not active.
    SherpaVideoInstallExportGate();
    SherpaVideoInstallMemoryPressureObserver();
    (void)reg.SweepOrphans();
    reg.SetEventSink([](const std::string &type, const std::string &bufferId,
                        const std::string &json) {
      SherpaOnnx *mod = gVideoModule;
      if (mod == nil) return;
      NSString *t = [NSString stringWithUTF8String:type.c_str()];
      NSString *bid = [NSString stringWithUTF8String:bufferId.c_str()];
      [mod sendEventWithName:@"SherpaOnnxVideoEvent"
                        body:@{
                          @"type" : t ?: @"",
                          @"liveBufferId" : bid ?: @"",
                          @"payload" : [NSString stringWithUTF8String:json.c_str()]
                              ?: @"",
                        }];
    });
    sherpa_onnx::codec::SetEventSink([](const std::string &json) {
      SherpaOnnx *mod = gVideoModule;
      if (mod == nil) return;
      [mod sendEventWithName:@"SherpaOnnxCodecEvent"
                        body:@{
                          @"type" : @"codec",
                          @"payload" : [NSString stringWithUTF8String:json.c_str()]
                              ?: @"",
                        }];
    });
  });
}

NSDictionary *VideoInfoDict(const VideoBufferInfo &info) {
  NSString *kind = info.kind == VideoKind::Live ? @"liveVideoBuffer"
                                                : @"offlineVideoBuffer";
  NSString *state = @"immutable";
  if (info.state == VideoBufferState::Recording) {
    state = @"recording";
  } else if (info.state == VideoBufferState::Finished) {
    state = @"finished";
  }
  NSMutableDictionary *dict = [@{
    @"bufferId" : [NSString stringWithUTF8String:info.bufferId.c_str()],
    @"kind" : kind,
    @"state" : state,
    @"frameCount" : @(info.frameCount),
    @"liveEdgeUs" : @(info.liveEdgeUs),
    @"totalFramesWritten" : @(info.totalFramesWritten),
    @"ringEvictedFrames" : @(info.ringEvictedFrames),
    @"hasActiveSpool" : info.hasActiveSpool ? @"true" : @"false",
    @"seekableStartUs" : @(info.seekableRange.startUs),
    @"seekableEndUs" : @(info.seekableRange.endUs),
  } mutableCopy];
  if (info.audio) {
    const char *codec = info.audio->codecName.empty()
                            ? sherpa_onnx::video::AudioCodecName(info.audio->codec)
                            : info.audio->codecName.c_str();
    dict[@"audioCodec"] = [NSString stringWithUTF8String:codec];
    dict[@"audioDecodable"] = info.audio->decodable ? @"true" : @"false";
    dict[@"audioSampleRate"] = @(info.audio->sampleRate);
    dict[@"audioChannels"] = @(info.audio->channels);
    dict[@"audioStartUs"] = @(info.audioRange.startUs);
    dict[@"audioDurationUs"] =
        @(info.audioRange.endUs > info.audioRange.startUs
              ? info.audioRange.endUs - info.audioRange.startUs
              : 0);
  }
  if (!info.decoderJson.empty()) {
    dict[@"decoder"] = [NSString stringWithUTF8String:info.decoderJson.c_str()];
  }
  return dict;
}

std::optional<sherpa_onnx::codec::Policy> PolicyFromDict(NSDictionary *options,
                                                         NSString *key) {
  if (![options isKindOfClass:[NSDictionary class]]) return std::nullopt;
  id raw = options[key];
  if (![raw isKindOfClass:[NSString class]]) return std::nullopt;
  return sherpa_onnx::codec::ParsePolicy([(NSString *)raw UTF8String]);
}

NSDictionary *VideoError(const char *code, const std::string &msg) {
  return @{
    @"errorCode" : [NSString stringWithUTF8String:code ? code : "VIDEO_INTERNAL_ERROR"],
    @"errorMessage" : [NSString stringWithUTF8String:msg.c_str()] ?: @"",
  };
}

}  // namespace

void BindVideoModule(SherpaOnnx *mod) {
  gVideoModule = mod;
  EnsureVideoInit();
}

/**
 * E23: the canvas and per-segment framing of an options dictionary (the
 * `framing` array and the `canvasColor` string), or empty.
 */
static sherpa_onnx::video::compose::FramingWire FramingFromOptions(NSDictionary *options) {
  sherpa_onnx::video::compose::FramingWire out;
  if (![options isKindOfClass:[NSDictionary class]]) return out;
  NSArray *a = [options[@"framing"] isKindOfClass:[NSArray class]] ? options[@"framing"] : nil;
  for (id n in a) {
    out.numbers.push_back([n respondsToSelector:@selector(doubleValue)] ? [n doubleValue] : 0.0);
  }
  if ([options[@"canvasColor"] isKindOfClass:[NSString class]]) {
    out.canvasColor = [options[@"canvasColor"] UTF8String];
  }
  return out;
}

/**
 * E26 `texts[]` of exportVideo / exportVideoFrame as the JSON string the native
 * text stage parses. A `style.fontFile` `FileSource` is resolved to a path; its
 * read handle goes to `handles` (the caller cleans up after the export). Returns
 * nil with `code` / `message` set on a bad description; an empty string means
 * no texts.
 */
static NSString *VideoTextsJson(NSArray *texts, NSMutableArray<FileIOReadHandle *> *handles,
                                NSString **code, NSString **message) {
  if (![texts isKindOfClass:[NSArray class]] || texts.count == 0) return @"";
  NSMutableArray *out = [NSMutableArray arrayWithCapacity:texts.count];
  for (NSUInteger i = 0; i < texts.count; ++i) {
    NSDictionary *t = [texts[i] isKindOfClass:[NSDictionary class]] ? texts[i] : nil;
    if (t == nil) {
      *code = @"VIDEO_INVALID_ARGUMENT";
      *message = [NSString stringWithFormat:@"texts[%lu] must be an object", (unsigned long)i];
      return nil;
    }
    NSMutableDictionary *copy = [t mutableCopy];
    NSDictionary *style = [t[@"style"] isKindOfClass:[NSDictionary class]] ? t[@"style"] : nil;
    NSDictionary *font = [style[@"fontFile"] isKindOfClass:[NSDictionary class]] ? style[@"fontFile"] : nil;
    if (font != nil) {
      NSString *c = nil;
      NSString *m = nil;
      FileIOReadHandle *rh = [FileIOResolver resolveSource:font error:&c message:&m];
      NSString *path = rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                                 source:font
                                                                  error:&c
                                                                message:&m]
                          : nil;
      if (path.length == 0) {
        [rh cleanup];
        *code = c ?: @"VIDEO_INVALID_ARGUMENT";
        *message = m ?: [NSString stringWithFormat:@"texts[%lu].style.fontFile", (unsigned long)i];
        return nil;
      }
      [handles addObject:rh];
      NSMutableDictionary *styleCopy = [style mutableCopy];
      styleCopy[@"fontFile"] = path;
      copy[@"style"] = styleCopy;
    }
    [out addObject:copy];
  }
  NSError *err = nil;
  NSData *data = [NSJSONSerialization dataWithJSONObject:out options:0 error:&err];
  if (data == nil) {
    *code = @"VIDEO_INVALID_ARGUMENT";
    *message = [NSString stringWithFormat:@"texts: %@", err.localizedDescription];
    return nil;
  }
  return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

/**
 * E24: the composition (`{ sources, pieces, layers }`, built by JS) as one JSON
 * string for the native `ParseCompositionJson`; every image FileSource is
 * resolved to a path (its handle goes to `handles`, cleaned up after the call).
 * Videos are offline VideoBuffers already. `@""` when there is none.
 */
/**
 * E25: the log curve AVFoundation reads from a file's video format
 * description (`kCMFormatDescriptionExtension_LogTransferFunction`, iOS 17.2+);
 * None below that or when the file says none.
 */
static sherpa_onnx::video::StreamLogCurve SherpaAppleLogCurve(NSString *path) {
  if (@available(iOS 17.2, macOS 14.2, *)) {
    AVURLAsset *asset = [AVURLAsset URLAssetWithURL:[NSURL fileURLWithPath:path] options:nil];
    __block CMFormatDescriptionRef desc = nullptr;
    dispatch_semaphore_t done = dispatch_semaphore_create(0);
    [asset loadTracksWithMediaType:AVMediaTypeVideo
                 completionHandler:^(NSArray<AVAssetTrack *> *tracks, NSError *) {
                   AVAssetTrack *t = tracks.firstObject;
                   if (t == nil) {
                     dispatch_semaphore_signal(done);
                     return;
                   }
                   [t loadValuesAsynchronouslyForKeys:@[ @"formatDescriptions" ]
                                    completionHandler:^{
                                      id d = t.formatDescriptions.firstObject;
                                      if (d != nil) desc = (CMFormatDescriptionRef)CFBridgingRetain(d);
                                      dispatch_semaphore_signal(done);
                                    }];
                 }];
    // Bounded: a probe never waits long for this cross-check.
    if (dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, 2 * NSEC_PER_SEC)) != 0 ||
        desc == nullptr) {
      return sherpa_onnx::video::StreamLogCurve::None;
    }
    CFTypeRef v = CMFormatDescriptionGetExtension(desc, kCMFormatDescriptionExtension_LogTransferFunction);
    sherpa_onnx::video::StreamLogCurve curve = sherpa_onnx::video::StreamLogCurve::None;
    if (v != nullptr && CFGetTypeID(v) == CFStringGetTypeID()) {
      if (CFEqual(v, kCMFormatDescriptionLogTransferFunction_AppleLog)) {
        curve = sherpa_onnx::video::StreamLogCurve::AppleLog;
      } else {
        curve = sherpa_onnx::video::StreamLogCurve::AppleLog2;
      }
    }
    CFRelease(desc);
    return curve;
  }
  return sherpa_onnx::video::StreamLogCurve::None;
}

NSString *SherpaVideoCompositionJson(id composition, NSMutableArray<FileIOReadHandle *> *handles,
                                     NSString **code, NSString **message) {
  if (![composition isKindOfClass:[NSDictionary class]]) return @"";
  NSDictionary *c = composition;
  NSMutableDictionary *out = [c mutableCopy];
  NSArray *sources = [c[@"sources"] isKindOfClass:[NSArray class]] ? c[@"sources"] : @[];
  NSMutableArray *resolved = [NSMutableArray arrayWithCapacity:sources.count];
  for (NSUInteger i = 0; i < sources.count; ++i) {
    NSDictionary *src = [sources[i] isKindOfClass:[NSDictionary class]] ? sources[i] : nil;
    NSDictionary *image = [src[@"image"] isKindOfClass:[NSDictionary class]] ? src[@"image"] : nil;
    if (image == nil) {
      [resolved addObject:src ?: @{}];
      continue;
    }
    NSString *ec = nil;
    NSString *em = nil;
    FileIOReadHandle *rh = [FileIOResolver resolveSource:image error:&ec message:&em];
    NSString *path = rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                               source:image
                                                                error:&ec
                                                              message:&em]
                        : nil;
    if (path.length == 0) {
      [rh cleanup];
      *code = ec ?: @"VIDEO_INVALID_ARGUMENT";
      *message = em ?: [NSString stringWithFormat:@"composition source %lu: image", (unsigned long)i];
      return nil;
    }
    [handles addObject:rh];
    [resolved addObject:@{@"image" : path}];
  }
  out[@"sources"] = resolved;
  // E25: the LUT FileSources of `colour.luts` become paths, like the images.
  NSDictionary *colour = [c[@"color"] isKindOfClass:[NSDictionary class]] ? c[@"color"] : nil;
  if (colour != nil) {
    NSMutableDictionary *col = [colour mutableCopy];
    NSArray *luts = [colour[@"luts"] isKindOfClass:[NSArray class]] ? colour[@"luts"] : @[];
    NSMutableArray *paths = [NSMutableArray arrayWithCapacity:luts.count];
    for (NSUInteger i = 0; i < luts.count; ++i) {
      NSDictionary *lut = [luts[i] isKindOfClass:[NSDictionary class]] ? luts[i] : nil;
      NSString *ec = nil;
      NSString *em = nil;
      FileIOReadHandle *rh = lut ? [FileIOResolver resolveSource:lut error:&ec message:&em] : nil;
      NSString *path = rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                                 source:lut
                                                                  error:&ec
                                                                message:&em]
                          : nil;
      if (path.length == 0) {
        [rh cleanup];
        *code = ec ?: @"VIDEO_INVALID_ARGUMENT";
        *message = em ?: [NSString stringWithFormat:@"color.luts[%lu]: not a readable file",
                                                    (unsigned long)i];
        return nil;
      }
      [handles addObject:rh];
      [paths addObject:path];
    }
    col[@"luts"] = paths;
    out[@"color"] = col;
  }
  NSError *err = nil;
  NSData *data = [NSJSONSerialization dataWithJSONObject:out options:0 error:&err];
  if (data == nil) {
    *code = @"VIDEO_INVALID_ARGUMENT";
    *message = [NSString stringWithFormat:@"composition: %@", err.localizedDescription];
    return nil;
  }
  return [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
}

// Long video work (file opens, probes, ingests) off the module's queue. Not
// serial: an ingest that runs for the length of its clip must not hold the others.
static dispatch_queue_t VideoWorkQueue() {
  return dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0);
}

@implementation SherpaOnnx (VideoBuffer)

- (void)runVideoFileProbe:(NSDictionary *)source
             durationOnly:(BOOL)durationOnly
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  if (![source isKindOfClass:[NSDictionary class]]) {
    reject(@"VIDEO_INVALID_ARGUMENT", @"source must be a FileSource", nil);
    return;
  }
  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (!readHandle) {
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"Failed to resolve FileSource", nil);
    return;
  }
  NSString *path = [FileIOResolver demuxableFilePathFromHandle:readHandle
                                                        source:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (path.length == 0) {
    [readHandle cleanup];
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"FileSource is not a readable file", nil);
    return;
  }
  // Off the module queue (as on Android): the probe opens and reads the file.
  dispatch_async(VideoWorkQueue(), ^{
    sherpa_onnx::video::VideoFileProbe probe;
    auto st = sherpa_onnx::video::ProbeVideoFile([path UTF8String], &probe);
    [readHandle cleanup];
    if ([FileIOResolver isNofdCachePath:path]) {
      [FileIOResolver unpinNofdPath:path];
    }
    if (!st.ok) {
      reject([NSString stringWithUTF8String:st.errorCode.c_str()] ?: @"VIDEO_INTERNAL_ERROR",
             [NSString stringWithUTF8String:st.errorMessage.c_str()] ?: @"probe failed",
             nil);
      return;
    }
    if (durationOnly) {
      resolve(@{
        @"durationUs" : @(probe.durationUs),
        @"isExact" : @(probe.durationExact),
      });
      return;
    }
    NSMutableDictionary *dict = [@{
      @"inputFormatName" : [NSString stringWithUTF8String:probe.inputFormatName.c_str()]
          ?: @"unknown",
      @"codecName" : [NSString stringWithUTF8String:probe.codecName.c_str()] ?: @"unknown",
      @"codedWidth" : @(probe.codedWidth),
      @"codedHeight" : @(probe.codedHeight),
      @"displayWidth" : @(probe.displayWidth),
      @"displayHeight" : @(probe.displayHeight),
      @"rotation" : @(probe.rotation),
      @"color" : @{
        @"primaries" : @(probe.color.primaries),
        @"transfer" : @(probe.color.transfer),
        @"matrix" : @(probe.color.matrix),
        @"range" : @(probe.color.range),
      },
    } mutableCopy];
    if (probe.audioCodecName && !probe.audioCodecName->empty()) {
      dict[@"audioCodecName"] =
          [NSString stringWithUTF8String:probe.audioCodecName->c_str()];
    }
    // E25: Apple's own reading of the log transfer function (iOS 17.2+), in
    // case a file carries it where the sample entry's `logs` atom parse does not
    // look; the C++ detection covers every other OS version and Android.
    if (probe.log == sherpa_onnx::video::StreamLogCurve::None) {
      probe.log = SherpaAppleLogCurve(path);
    }
    // E25: curve, bit depth, Dolby Vision, HDR metadata (one JSON from C++).
    dict[@"colorJson"] =
        [NSString stringWithUTF8String:sherpa_onnx::video::ProbeColourJson(probe).c_str()] ?: @"{}";
    resolve(dict);
  });
}

- (void)probeVideoFileDuration:(NSDictionary *)source
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject {
  [self runVideoFileProbe:source durationOnly:YES resolve:resolve reject:reject];
}

- (void)probeVideoFileContainer:(NSDictionary *)source
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject {
  [self runVideoFileProbe:source durationOnly:NO resolve:resolve reject:reject];
}

- (void)createOfflineVideoBufferFromFile:(NSDictionary *)source
                                 options:(NSDictionary *)options
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  if (![source isKindOfClass:[NSDictionary class]]) {
    reject(@"VIDEO_INVALID_ARGUMENT", @"source must be a FileSource", nil);
    return;
  }
  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (!readHandle) {
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"Failed to resolve FileSource", nil);
    return;
  }
  NSString *path = [FileIOResolver demuxableFilePathFromHandle:readHandle
                                                        source:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (path.length == 0) {
    [readHandle cleanup];
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"FileSource is not a readable file", nil);
    return;
  }
  VIDEO_LOGI("video.file createOfflineFromFile kind=%s path=%s",
             [[source[@"kind"] description] UTF8String] ?: "?",
             [path UTF8String]);
  const auto policy = PolicyFromDict(options, @"decodePolicy");
  // The open reads the whole file's packet index: off the module queue, so
  // other calls (and previews) are not held while a long file is indexed.
  dispatch_async(VideoWorkQueue(), ^{
    auto r = VideoRegistry::Instance().CreateOfflineFromFile([path UTF8String]);
    [readHandle cleanup];
    if (!r.ok()) {
      if ([FileIOResolver isNofdCachePath:path]) {
        [FileIOResolver unpinNofdPath:path];
      }
      resolve(VideoError(r.status.errorCode.c_str(), r.status.errorMessage));
      return;
    }
    if ([FileIOResolver isNofdCachePath:path]) {
      NSString *bid = [NSString stringWithUTF8String:r.value->id().c_str()];
      [FileIOResolver retainNofdPinForBuffer:bid path:path];
    }
    r.value->SetDecodePolicy(policy);
    resolve(VideoInfoDict(r.value->Info()));
  });
}

- (void)createEmptyLiveVideoBuffer:(NSDictionary *)options
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  // The capacities cross in ms (policy); the rings keep µs.
  const double ringMs =
      [options[@"ringMs"] respondsToSelector:@selector(doubleValue)]
          ? [options[@"ringMs"] doubleValue]
          : 0;
  const double retentionMs =
      [options[@"retentionMs"] respondsToSelector:@selector(doubleValue)]
          ? [options[@"retentionMs"] doubleValue]
          : 0;
  const std::string retentionPath =
      [options[@"retentionPath"] isKindOfClass:[NSString class]]
          ? std::string([options[@"retentionPath"] UTF8String])
          : std::string();
  LiveVideoOptions opts;
  auto parsed = sherpa_onnx::video::ParseLiveVideoOptions(
      ringMs, [options[@"retentionMode"] intValue], retentionMs,
      retentionPath, &opts);
  if (!parsed.ok) {
    reject(@(parsed.errorCode.c_str()), @(parsed.errorMessage.c_str()), nil);
    return;
  }
  auto r = VideoRegistry::Instance().CreateLive(opts);
  if (!r.ok() || !r.value) {
    reject(@"VIDEO_INTERNAL_ERROR", @"live video create failed", nil);
    return;
  }
  r.value->SetDecodePolicy(PolicyFromDict(options, @"decodePolicy"));
  resolve(VideoInfoDict(r.value->Info()));
}

- (void)ingestFileToLiveVideoBuffer:(NSString *)liveBufferId
                             source:(NSDictionary *)source
                            options:(NSDictionary *)options
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  if (![source isKindOfClass:[NSDictionary class]]) {
    reject(@"VIDEO_INVALID_ARGUMENT", @"source must be a FileSource", nil);
    return;
  }
  auto live = VideoRegistry::Instance().GetLive(
      liveBufferId ? [liveBufferId UTF8String] : "");
  if (!live) {
    resolve(VideoError("VIDEO_BUFFER_NOT_FOUND", "live buffer not found"));
    return;
  }
  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *readHandle = [FileIOResolver resolveSource:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (!readHandle) {
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"Failed to resolve FileSource", nil);
    return;
  }
  NSString *path = [FileIOResolver demuxableFilePathFromHandle:readHandle
                                                        source:source
                                                         error:&errCode
                                                       message:&errMsg];
  if (path.length == 0) {
    [readHandle cleanup];
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"FileSource is not a readable file", nil);
    return;
  }
  LiveIngestOptions opts;
  NSString *pacing = options[@"pacing"];
  if ([pacing isEqualToString:@"realtime"]) {
    opts.pacing = sherpa_onnx::video::IngestPacing::Realtime;
  }
  if (options[@"includeAudio"] != nil) {
    opts.includeAudio = [options[@"includeAudio"] boolValue];
  }
  VIDEO_LOGI("video.file ingestFile live=%s kind=%s path=%s",
             liveBufferId ? [liveBufferId UTF8String] : "",
             [[source[@"kind"] description] UTF8String] ?: "?",
             [path UTF8String]);
  // A realtime ingest takes as long as the clip: it runs on a worker and
  // resolves when it is done (or stopped by finalize / release), so the
  // module queue (getVideoBufferInfo, createVideoPreviewPlayer, finalize)
  // stays free meanwhile.
  dispatch_async(VideoWorkQueue(), ^{
    auto st = LiveIngest::Run([path UTF8String], live.get(), opts);
    [readHandle cleanup];
    if ([FileIOResolver isNofdCachePath:path]) {
      [FileIOResolver unpinNofdPath:path];
    }
    if (!st.ok) {
      resolve(VideoError(st.errorCode.c_str(), st.errorMessage));
      return;
    }
    resolve(VideoInfoDict(live->Info()));
  });
}

- (void)finalizeLiveVideoBuffer:(NSString *)liveBufferId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  auto live = VideoRegistry::Instance().GetLive(
      liveBufferId ? [liveBufferId UTF8String] : "");
  if (!live) {
    resolve(VideoError("VIDEO_BUFFER_NOT_FOUND", "live buffer not found"));
    return;
  }
  auto st = live->Finish();
  if (!st.ok) {
    resolve(VideoError(st.errorCode.c_str(), st.errorMessage));
    return;
  }
  resolve(VideoInfoDict(live->Info()));
}

- (void)getVideoBufferInfo:(NSString *)bufferId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  auto e = VideoRegistry::Instance().Get(bufferId ? [bufferId UTF8String] : "");
  if (!e) {
    reject(@"VIDEO_BUFFER_NOT_FOUND", @"video buffer not found", nil);
    return;
  }
  resolve(VideoInfoDict(e->Info()));
}

- (void)getVideoKeyframeTimes:(NSString *)bufferId
                       fromUs:(double)fromUs
                         toUs:(double)toUs
                     maxCount:(double)maxCount
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  auto e = VideoRegistry::Instance().Get(bufferId ? [bufferId UTF8String] : "");
  NSMutableArray *arr = [NSMutableArray array];
  if (e && e->timeline()) {
    auto times = e->timeline()->KeyframeTimes(
        (int64_t)fromUs, (int64_t)toUs, (size_t)MAX(0, (int)maxCount));
    for (int64_t t : times) {
      [arr addObject:@(t)];
    }
  }
  resolve(arr);
}

- (void)configureCodecs:(NSDictionary *)options
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  EnsureVideoInit();
  NSDictionary *video = [options isKindOfClass:[NSDictionary class]]
                            ? options[@"video"]
                            : nil;
  NSDictionary *image = [options isKindOfClass:[NSDictionary class]]
                            ? options[@"image"]
                            : nil;
  NSDictionary *budgets = [options isKindOfClass:[NSDictionary class]]
                              ? options[@"budgets"]
                              : nil;
  auto cstr = [](id v) -> const char * {
    if (![v isKindOfClass:[NSString class]]) return nullptr;
    return [v UTF8String];
  };
  auto nint = [](id v) -> int {
    if ([v respondsToSelector:@selector(intValue)]) return [v intValue];
    return 0;
  };
  int b[6] = {
      nint(budgets[@"hwVideoDecode"]), nint(budgets[@"hwVideoDisplay"]),
      nint(budgets[@"hwVideoEncode"]),  nint(budgets[@"swVideoDecode"]),
      nint(budgets[@"swVideoEncode"]),  nint(budgets[@"platformImageDecode"]),
  };
  auto st = sherpa_onnx::codec::CodecRuntime::Instance().ConfigureFromNative(
      cstr(video[@"decode"]), cstr(video[@"display"]), cstr(video[@"encode"]),
      cstr(image[@"decode"]), cstr(image[@"encode"]), b);
  if (b[0] > 0) {
    sherpa_onnx::video::DecoderPool::Instance().SetMaxSessions(
        sherpa_onnx::video::DecoderClass::Cpu, b[0]);
  }
  if (b[1] > 0) {
    sherpa_onnx::video::DecoderPool::Instance().SetMaxSessions(
        sherpa_onnx::video::DecoderClass::Display, b[1]);
  }
  if (!st.ok) {
    reject([NSString stringWithUTF8String:st.errorCode.c_str()],
           [NSString stringWithUTF8String:st.errorMessage.c_str()], nil);
    return;
  }
  resolve(nil);
}

- (void)getCodecInfo:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  EnsureVideoInit();
  const std::string json =
      sherpa_onnx::codec::CodecRuntime::Instance().InfoJson();
  resolve([NSString stringWithUTF8String:json.c_str()]);
}

- (void)startLiveVideoAudioTap:(NSString *)videoBufferId
             liveAudioBufferId:(NSString *)liveAudioBufferId
           targetSampleRateHz:(double)targetSampleRateHz
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunPipelineControl([@"videoAudioTap:" stringByAppendingString:videoBufferId ?: @""], @"VIDEO_INTERNAL_ERROR", reject, ^{
  BindVideoModule(self);
  auto entry = VideoRegistry::Instance().Get(
      videoBufferId ? [videoBufferId UTF8String] : "");
  if (!entry) {
    reject(@"VIDEO_BUFFER_NOT_FOUND", @"buffer not found", nil);
    return;
  }
  std::string audioId = liveAudioBufferId ? [liveAudioBufferId UTF8String] : "";
  auto tap = std::make_unique<sherpa_onnx::video::LiveAudioTap>();
  int64_t mediaStartUs = 0;
  auto st = tap->Start(entry, (int)targetSampleRateHz,
                       [audioId](const float *samples, int n, int sr) {
                         std::string code, msg;
                         pa_append_samples_to_live(audioId, samples,
                                                   static_cast<size_t>(n), sr,
                                                   &code, &msg);
                       },
                       &mediaStartUs);
  if (!st.ok) {
    reject(@(st.errorCode.c_str()), @(st.errorMessage.c_str()), nil);
    return;
  }
  std::string vid = videoBufferId ? [videoBufferId UTF8String] : "";
  {
    std::lock_guard<std::mutex> lock(gLiveAudioTapMu);
    auto it = gLiveAudioTaps.find(vid);
    if (it != gLiveAudioTaps.end()) it->second->Stop();
    gLiveAudioTaps[vid] = std::move(tap);
  }
  // Media time of the tap's PCM sample 0 (the oldest audio the buffer held).
  resolve(@{ @"mediaStartUs" : @((double)mediaStartUs) });
  });
}

- (void)stopLiveVideoAudioTap:(NSString *)videoBufferId
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject {
  SherpaOnnxRunPipelineControl([@"videoAudioTap:" stringByAppendingString:videoBufferId ?: @""], @"VIDEO_INTERNAL_ERROR", reject, ^{
  std::string vid = videoBufferId ? [videoBufferId UTF8String] : "";
  std::unique_ptr<sherpa_onnx::video::LiveAudioTap> tap;
  {
    std::lock_guard<std::mutex> lock(gLiveAudioTapMu);
    auto it = gLiveAudioTaps.find(vid);
    if (it != gLiveAudioTaps.end()) {
      tap = std::move(it->second);
      gLiveAudioTaps.erase(it);
    }
  }
  if (tap) tap->Stop();
  resolve(nil);
  });
}

- (void)releasePipelineVideoBuffer:(NSString *)bufferId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  VideoRegistry::Instance().Release(bufferId ? [bufferId UTF8String] : "");
  if (bufferId.length > 0) {
    [FileIOResolver releaseNofdPinForBuffer:bufferId];
  }
  resolve(nil);
}

- (void)createOfflineImageBufferFromVideo:(NSString *)bufferId
                                  options:(NSDictionary *)options
                                  resolve:(RCTPromiseResolveBlock)resolve
                                   reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  NSString *operationId = options[@"operationId"];
  if (![operationId isKindOfClass:[NSString class]] || [operationId length] == 0) {
    operationId = [[NSUUID UUID] UUIDString];
  }
  ImageBridgeRequest req;
  if ([options[@"sampling"] respondsToSelector:@selector(intValue)]) {
    req.sampling = static_cast<SamplingMode>([options[@"sampling"] intValue]);
  }
  if ([options[@"uniformCount"] respondsToSelector:@selector(intValue)]) {
    req.uniformCount = [options[@"uniformCount"] intValue];
  }
  if ([options[@"fps"] respondsToSelector:@selector(doubleValue)]) {
    req.fps = [options[@"fps"] doubleValue];
  }
  if ([options[@"maxSide"] respondsToSelector:@selector(intValue)]) {
    req.maxSide = [options[@"maxSide"] intValue];
  }
  id times = options[@"timesUs"];
  if ([times isKindOfClass:[NSArray class]]) {
    for (id v in (NSArray *)times) {
      req.timesUs.push_back((int64_t)[v longLongValue]);
    }
  }
  // Registered on the calling thread before the work is queued, in the one native cancel registry
  // (common/SoCancel.h); the block owns the registration and ends it with the run.
  std::string opId = [operationId UTF8String];
  auto cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
      opId, sherpaonnx::cancel::Early::kIgnore, sherpaonnx::cancel::Group::kDecode);
  std::string idStr = bufferId ? [bufferId UTF8String] : "";
  __weak SherpaOnnx *weakSelf = self;
  NSString *opIdNs = operationId;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    auto r = sherpa_onnx::video::VideoImageBridge::CreateImageBuffer(
        idStr, req, cancelScope->flag(),
        [weakSelf, opIdNs](int percent, int completed, int total, int64_t ptsUs) {
          SherpaOnnx *strongSelf = weakSelf;
          if (!strongSelf) return;
          dispatch_async(dispatch_get_main_queue(), ^{
            [strongSelf sendEventWithName:@"decodeProgress"
                                     body:@{
                                       @"operationId" : opIdNs,
                                       @"percent" : @(percent),
                                       @"completed" : @(completed),
                                       @"total" : @(total),
                                       @"ptsUs" : @((double)ptsUs),
                                     }];
          });
        });
    if (!r.status.ok) {
      NSString *code = [NSString stringWithUTF8String:r.status.errorCode.c_str()];
      NSString *msg = [NSString stringWithUTF8String:r.status.errorMessage.c_str()];
      dispatch_async(dispatch_get_main_queue(), ^{
        reject(code, msg, nil);
      });
      return;
    }
    NSString *imageId =
        [NSString stringWithUTF8String:r.imageBufferId.c_str()];
    NSNumber *frameCount = @(r.frameCount);
    dispatch_async(dispatch_get_main_queue(), ^{
      resolve(@{
        @"imageBufferId" : imageId,
        @"frameCount" : frameCount,
      });
    });
  });
}

- (void)createOfflineAudioBufferFromVideo:(NSString *)bufferId
                                  options:(NSDictionary *)options
                                  resolve:(RCTPromiseResolveBlock)resolve
                                   reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  NSString *operationId = options[@"operationId"];
  if (![operationId isKindOfClass:[NSString class]] || [operationId length] == 0) {
    operationId = [[NSUUID UUID] UUIDString];
  }
  int64_t startUs = 0;
  int64_t endUs = -1;
  int targetRate = 16000;
  if ([options[@"startUs"] respondsToSelector:@selector(longLongValue)]) {
    startUs = [options[@"startUs"] longLongValue];
  }
  if ([options[@"endUs"] respondsToSelector:@selector(longLongValue)]) {
    endUs = [options[@"endUs"] longLongValue];
  }
  if ([options[@"targetSampleRateHz"] respondsToSelector:@selector(intValue)]) {
    targetRate = [options[@"targetSampleRateHz"] intValue];
  }
  // Registered on the calling thread before the work is queued, in the one native cancel registry
  // (common/SoCancel.h); the block owns the registration and ends it with the run.
  std::string opId = [operationId UTF8String];
  auto cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
      opId, sherpaonnx::cancel::Early::kIgnore, sherpaonnx::cancel::Group::kDecode);
  std::string idStr = bufferId ? [bufferId UTF8String] : "";
  __weak SherpaOnnx *weakSelf = self;
  NSString *opIdNs = operationId;
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    auto e = VideoRegistry::Instance().Get(idStr);
    if (!e) {
      dispatch_async(dispatch_get_main_queue(), ^{
        reject(@"VIDEO_BUFFER_NOT_FOUND", @"extract", nil);
      });
      return;
    }
    NSString *outF32 = [NSTemporaryDirectory()
        stringByAppendingPathComponent:
            [NSString stringWithFormat:@"vid_aud_%s.f32",
                                       sherpa_onnx::video::UuidV4().c_str()]];
    sherpa_onnx::video::AudioExtractOptions opts;
    opts.rangeStartUs = startUs;
    opts.rangeEndUs = endUs;
    opts.targetSampleRate = targetRate;
    sherpa_onnx::video::AudioExtractResult result;
    auto st = sherpa_onnx::video::VideoAudioExtractor::Run(
        e, opts, [outF32 UTF8String], cancelScope->flag(),
        [weakSelf, opIdNs](int percent, int64_t decodedUs) {
          SherpaOnnx *strongSelf = weakSelf;
          if (!strongSelf) return;
          dispatch_async(dispatch_get_main_queue(), ^{
            [strongSelf sendEventWithName:@"decodeProgress"
                                     body:@{
                                       @"operationId" : opIdNs,
                                       @"decodedUs" : @((double)decodedUs),
                                       @"percent" : @(percent),
                                     }];
          });
        },
        &result);
    if (!st.ok) {
      NSString *code = [NSString stringWithUTF8String:st.errorCode.c_str()];
      NSString *msg = [NSString stringWithUTF8String:st.errorMessage.c_str()];
      dispatch_async(dispatch_get_main_queue(), ^{
        reject(code, msg, nil);
      });
      return;
    }
    std::string audioId;
    std::string errCode;
    std::string errMsg;
    if (!pa_create_offline_from_f32_file(result.path, result.sampleRate, 1,
                                         &audioId, &errCode, &errMsg)) {
      unlink(result.path.c_str());
      dispatch_async(dispatch_get_main_queue(), ^{
        reject([NSString stringWithUTF8String:errCode.c_str()],
               [NSString stringWithUTF8String:errMsg.c_str()], nil);
      });
      return;
    }
    const int64_t durationUs =
        result.sampleRate > 0
            ? (int64_t)result.numSamples * 1000000 / (int64_t)result.sampleRate
            : 0;
    dispatch_async(dispatch_get_main_queue(), ^{
      resolve(@{
        @"bufferId" : [NSString stringWithUTF8String:audioId.c_str()],
        @"kind" : @"offlinePcmBuffer",
        @"state" : @"immutable",
        @"sampleRate" : @(result.sampleRate),
        @"channelCount" : @(1),
        @"numSamples" : @(result.numSamples),
        @"durationUs" : @((double)durationUs),
        @"mediaStartUs" : @((double)result.mediaStartUs),
        @"sourceCodec" : [NSString stringWithUTF8String:result.sourceCodec.c_str()]
            ?: @"",
        @"sourceSampleRate" : @(result.sourceSampleRate),
        @"sourceChannels" : @(result.sourceChannels),
      });
    });
  });
}

- (void)exportVideo:(NSString *)bufferId
        destination:(NSDictionary *)destination
             format:(NSString *)format
            options:(NSDictionary *)options
            resolve:(RCTPromiseResolveBlock)resolve
             reject:(RCTPromiseRejectBlock)reject {
  BindVideoModule(self);
  NSString *operationId = options[@"operationId"];
  if (![operationId isKindOfClass:[NSString class]] || [operationId length] == 0) {
    operationId = [[NSUUID UUID] UUIDString];
  }
  NSString *codecStr = [(options[@"codec"] ?: @"h264") lowercaseString];
  int bitrate = 2000000;
  if ([options[@"bitrate"] respondsToSelector:@selector(intValue)]) {
    bitrate = [options[@"bitrate"] intValue];
  }
  int64_t fromUs = -1;
  int64_t toUs = -1;
  int maxSide = 0;
  if ([options[@"fromUs"] respondsToSelector:@selector(longLongValue)]) {
    fromUs = [options[@"fromUs"] longLongValue];
  }
  if ([options[@"toUs"] respondsToSelector:@selector(longLongValue)]) {
    toUs = [options[@"toUs"] longLongValue];
  }
  if ([options[@"maxSide"] respondsToSelector:@selector(intValue)]) {
    maxSide = [options[@"maxSide"] intValue];
  }
  NSString *fmt = [(format ?: @"mp4") lowercaseString];
  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOWriteHandle *wh =
      [FileIOResolver resolveDestination:destination
                               overwrite:YES
                  createParentDirectories:YES
                                    error:&errCode
                                  message:&errMsg];
  if (!wh || wh.filePath.length == 0) {
    reject(errCode ?: @"VIDEO_INVALID_ARGUMENT",
           errMsg ?: @"Failed to resolve FileDestination", nil);
    return;
  }

  // Registered on the calling thread before the work is queued, in the one native cancel registry
  // (common/SoCancel.h); the block owns the registration and ends it with the run.
  std::string opId = [operationId UTF8String];
  auto cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
      opId, sherpaonnx::cancel::Early::kIgnore, sherpaonnx::cancel::Group::kDecode);
  std::string idStr = bufferId ? [bufferId UTF8String] : "";
  std::string pathStr = [wh.filePath UTF8String];
  std::string formatStr = [fmt UTF8String];
  sherpa_onnx::video::VideoExportOptions opts;
  if ([codecStr isEqualToString:@"hevc"]) {
    opts.codec = sherpa_onnx::video::VideoCodec::Hevc;
  } else if ([codecStr isEqualToString:@"vp9"]) {
    opts.codec = sherpa_onnx::video::VideoCodec::Vp9;
  } else {
    opts.codec = sherpa_onnx::video::VideoCodec::H264;
  }
  opts.bitrate = bitrate;
  opts.fromUs = fromUs;
  opts.toUs = toUs;
  opts.maxSide = maxSide;
  opts.framing = FramingFromOptions(options);
  opts.decodePolicy = PolicyFromDict(options, @"decodePolicy");
  opts.encodePolicy = PolicyFromDict(options, @"encodePolicy");

  NSString *audioSource = [options[@"audioSource"] isKindOfClass:[NSString class]]
                              ? options[@"audioSource"]
                              : @"track";
  if ([audioSource isEqualToString:@"none"]) {
    opts.audioSource = sherpa_onnx::video::ExportAudioSource::None;
  } else if ([audioSource isEqualToString:@"buffer"]) {
    NSString *audioId = [options[@"audioBufferId"] isKindOfClass:[NSString class]]
                            ? options[@"audioBufferId"]
                            : @"";
    auto pcm = sherpa_onnx::video::mix::BufferMixSource([audioId UTF8String]);
    if (!pcm.ok()) {
      [wh cleanup];
      reject([NSString stringWithUTF8String:pcm.status.errorCode.c_str()],
             [NSString stringWithUTF8String:pcm.status.errorMessage.c_str()], nil);
      return;
    }
    opts.audioSource = sherpa_onnx::video::ExportAudioSource::Pcm;
    opts.audioPcm = std::move(pcm.value);
  } else if ([audioSource isEqualToString:@"mix"]) {
    NSString *mixerId = [options[@"audioMixerId"] isKindOfClass:[NSString class]]
                            ? options[@"audioMixerId"]
                            : @"";
    auto mixer = sherpa_onnx::video::mix::MixRegistry::Instance().Get([mixerId UTF8String]);
    if (!mixer || !mixer->plan()) {
      [wh cleanup];
      reject(@"AUDIO_MIX_NOT_FOUND",
             [NSString stringWithFormat:@"audio mixer %@ not found", mixerId], nil);
      return;
    }
    opts.audioSource = sherpa_onnx::video::ExportAudioSource::Pcm;
    opts.audioPcm = std::make_shared<sherpa_onnx::video::mix::MixPcmSource>(mixer->plan());
  }

  NSArray *segments = [options[@"segments"] isKindOfClass:[NSArray class]]
                          ? options[@"segments"]
                          : nil;
  // [fromUs, toUs, blankUs] per segment; blankUs > 0 is a blank.
  if (segments.count % 3 != 0) {
    [wh cleanup];
    reject(@"VIDEO_INVALID_ARGUMENT", @"segment array", nil);
    return;
  }
  for (NSUInteger i = 0; i + 2 < segments.count; i += 3) {
    sherpa_onnx::video::ExportRange r;
    r.fromUs = [segments[i] longLongValue];
    r.toUs = [segments[i + 1] longLongValue];
    r.blankUs = [segments[i + 2] longLongValue];
    opts.segments.push_back(r);
  }

  // Overlay images are read by native code: resolve every FileSource to a path.
  NSMutableArray<FileIOReadHandle *> *overlayHandles = [NSMutableArray array];
  NSArray *overlays = [options[@"overlays"] isKindOfClass:[NSArray class]]
                          ? options[@"overlays"]
                          : nil;
  for (NSUInteger i = 0; i < overlays.count; ++i) {
    NSDictionary *o = [overlays[i] isKindOfClass:[NSDictionary class]] ? overlays[i] : nil;
    NSDictionary *image = [o[@"image"] isKindOfClass:[NSDictionary class]] ? o[@"image"] : nil;
    NSString *oCode = nil;
    NSString *oMsg = nil;
    FileIOReadHandle *rh =
        image ? [FileIOResolver resolveSource:image error:&oCode message:&oMsg] : nil;
    NSString *imagePath =
        rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                  source:image
                                                   error:&oCode
                                                 message:&oMsg]
           : nil;
    if (imagePath.length == 0) {
      [rh cleanup];
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      [wh cleanup];
      reject(oCode ?: @"VIDEO_INVALID_ARGUMENT",
             oMsg ?: [NSString stringWithFormat:@"overlay %lu: image is required",
                                                (unsigned long)i],
             nil);
      return;
    }
    [overlayHandles addObject:rh];
    auto num = ^double(NSString *key, double def) {
      id v = o[key];
      return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : def;
    };
    sherpa_onnx::video::ExportOverlaySpec spec;
    spec.imagePath = [imagePath UTF8String];
    spec.fromUs = static_cast<int64_t>(num(@"fromUs", 0));
    spec.toUs = static_cast<int64_t>(num(@"toUs", 0));
    spec.x = num(@"x", 0);
    spec.y = num(@"y", 0);
    spec.w = num(@"w", 1);
    spec.h = num(@"h", 1);
    spec.opacity = num(@"opacity", 1);
    opts.overlays.push_back(std::move(spec));
  }
  {
    NSString *tCode = nil;
    NSString *tMsg = nil;
    NSString *json = VideoTextsJson(options[@"texts"], overlayHandles, &tCode, &tMsg);
    if (json == nil) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      [wh cleanup];
      reject(tCode, tMsg, nil);
      return;
    }
    opts.textsJson = [json UTF8String];
    NSString *cjson = SherpaVideoCompositionJson(options[@"composition"], overlayHandles, &tCode, &tMsg);
    if (cjson == nil) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      [wh cleanup];
      reject(tCode, tMsg, nil);
      return;
    }
    opts.compositionJson = [cjson UTF8String];
  }

  NSArray *textTracks = [options[@"textTracks"] isKindOfClass:[NSArray class]]
                            ? options[@"textTracks"]
                            : nil;
  for (NSUInteger i = 0; i < textTracks.count; ++i) {
    NSDictionary *t = [textTracks[i] isKindOfClass:[NSDictionary class]] ? textTracks[i] : nil;
    NSString *codecName = [t[@"codec"] isKindOfClass:[NSString class]] ? t[@"codec"] : @"";
    sherpa_onnx::video::ExportTextTrackSpec spec;
    if (!sherpa_onnx::video::ExportTextCodecFromName([codecName UTF8String], &spec.codec)) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      [wh cleanup];
      reject(@"VIDEO_INVALID_ARGUMENT", @"text track codec", nil);
      return;
    }
    if ([t[@"language"] isKindOfClass:[NSString class]]) spec.language = [t[@"language"] UTF8String];
    if ([t[@"title"] isKindOfClass:[NSString class]]) spec.title = [t[@"title"] UTF8String];
    spec.isDefault = [t[@"isDefault"] respondsToSelector:@selector(boolValue)] && [t[@"isDefault"] boolValue];
    NSArray *times = [t[@"times"] isKindOfClass:[NSArray class]] ? t[@"times"] : @[];
    NSArray *texts = [t[@"texts"] isKindOfClass:[NSArray class]] ? t[@"texts"] : @[];
    for (NSUInteger k = 0; k < texts.count && k * 2 + 1 < times.count; ++k) {
      sherpa_onnx::video::ExportTextCue cue;
      cue.fromUs = [times[k * 2] longLongValue];
      cue.toUs = [times[k * 2 + 1] longLongValue];
      cue.text = [texts[k] isKindOfClass:[NSString class]] ? [texts[k] UTF8String] : "";
      spec.cues.push_back(std::move(cue));
    }
    opts.textTracks.push_back(std::move(spec));
  }

  __weak SherpaOnnx *weakSelf = self;
  NSString *opIdNs = operationId;
  NSDictionary *background =
      [options[@"background"] isKindOfClass:[NSDictionary class]] ? options[@"background"] : nil;
  // What the destination names before the export writes to it: a failure removes only a file
  // the export created or replaced.
  PaOutputSnapshot exportBefore;
  {
    // Everything is validated: only now may a file an audio buffer maps be moved aside.
    NSString *pCode = nil;
    NSString *pMsg = nil;
    exportBefore = pa_snapshot_output(std::string([wh.filePath UTF8String]));
    if (![wh prepareForOverwriteWithError:&pCode message:&pMsg]) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      [wh cleanup];
      reject(pCode, pMsg, nil);
      return;
    }
  }
  SherpaVideoExportBegin(opIdNs, background);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    // ObjC blocks capture locals as const; Run() writes decision fields.
    sherpa_onnx::video::VideoExportOptions mutOpts = opts;
    auto st = sherpa_onnx::video::VideoExportSession::Run(
        idStr, pathStr, formatStr, mutOpts, cancelScope->flag(),
        [weakSelf, opIdNs](int percent, int64_t encodedUs,
                           sherpa_onnx::video::ExportPhase phase) {
          SherpaVideoExportProgress(opIdNs, percent);
          SherpaOnnx *strongSelf = weakSelf;
          if (!strongSelf) return;
          NSString *phaseName =
              [NSString stringWithUTF8String:sherpa_onnx::video::ExportPhaseName(phase)];
          dispatch_async(dispatch_get_main_queue(), ^{
            [strongSelf sendEventWithName:@"decodeProgress"
                                     body:@{
                                       @"operationId" : opIdNs,
                                       @"percent" : @(percent),
                                       @"encodedUs" : @((double)encodedUs),
                                       @"phase" : phaseName,
                                     }];
          });
        });
    for (FileIOReadHandle *h in overlayHandles) [h cleanup];
    SherpaVideoExportEnd(opIdNs, st.ok);
    if (!st.ok) {
      // Delete first: cleanup may end the access to a security-scoped destination.
      if (pa_output_is_ours(exportBefore, std::string([wh.filePath UTF8String]))) {
        [[NSFileManager defaultManager] removeItemAtPath:wh.filePath error:nil];
      }
      [wh cleanup];
      NSString *code = [NSString stringWithUTF8String:st.errorCode.c_str()];
      NSString *msg = [NSString stringWithUTF8String:st.errorMessage.c_str()];
      dispatch_async(dispatch_get_main_queue(), ^{
        reject(code, msg, nil);
      });
      return;
    }
    NSString *resultPath = wh.resultPath.length > 0 ? wh.resultPath : wh.filePath;
    [wh cleanup];
    NSMutableDictionary *out = [@{
      @"outputKind" : @"fs",
      @"outputPath" : resultPath ?: wh.filePath,
    } mutableCopy];
    // `mutOpts` is what Run filled in (`opts` is the block's const copy).
    if (!mutOpts.decoderDecision.provider.empty()) {
      out[@"decoder"] = [NSString stringWithUTF8String:
          sherpa_onnx::codec::DecisionToJson(mutOpts.decoderDecision).c_str()];
    }
    if (!mutOpts.encoderDecision.provider.empty()) {
      out[@"encoder"] = [NSString stringWithUTF8String:
          sherpa_onnx::codec::DecisionToJson(mutOpts.encoderDecision).c_str()];
    }
    out[@"report"] = [NSString stringWithUTF8String:
        sherpa_onnx::video::ExportReportToJson(mutOpts.report).c_str()];
    dispatch_async(dispatch_get_main_queue(), ^{
      resolve(out);
    });
  });
}

/**
 * getMaxConcurrentVideoDecoders (E24): the decoder budget for a stream
 * (`compose::DecoderBudget`), as a dictionary.
 */
- (void)getMaxConcurrentVideoDecoders:(NSDictionary *)options
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject {
  EnsureVideoInit();
  sherpa_onnx::video::compose::DecodeStream stream;
  NSDictionary *o = [options isKindOfClass:[NSDictionary class]] ? options : @{};
  if ([o[@"codec"] isKindOfClass:[NSString class]]) stream.codec = [o[@"codec"] UTF8String];
  if ([o[@"width"] respondsToSelector:@selector(intValue)]) stream.width = [o[@"width"] intValue];
  if ([o[@"height"] respondsToSelector:@selector(intValue)]) stream.height = [o[@"height"] intValue];
  if ([o[@"fps"] respondsToSelector:@selector(doubleValue)]) stream.fps = [o[@"fps"] doubleValue];
  const std::string json = sherpa_onnx::video::compose::DecoderCountJson(stream);
  NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
  id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  if (![parsed isKindOfClass:[NSDictionary class]]) {
    reject(@"VIDEO_INTERNAL_ERROR", @"decoder budget", nil);
    return;
  }
  resolve(parsed);
}

/**
 * getHdrExportSupport (E25): the export's encoder input decision for 10-bit
 * HEVC over the catalog, confirmed by a VideoToolbox Main10 session; Dolby
 * Vision regeneration where VideoToolbox writes an RPU (iOS 18+).
 */
- (void)getHdrExportSupport:(RCTPromiseResolveBlock)resolve reject:(RCTPromiseRejectBlock)reject {
  EnsureVideoInit();
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    const auto s = sherpa_onnx::video::QueryHdrExportSupport(
        sherpa_onnx::video::HevcEncodeProviders(),
        [](const std::string&) { return sherpa_onnx::video::VideoToolboxHevcMain10Available(); },
        sherpa_onnx::video::VideoToolboxDolbyVisionAvailable());
    const std::string json = sherpa_onnx::video::HdrExportSupportToJson(s);
    NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
    id parsed = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
    if (![parsed isKindOfClass:[NSDictionary class]]) {
      reject(@"VIDEO_INTERNAL_ERROR", @"hdr export support", nil);
      return;
    }
    resolve(parsed);
  });
}

/**
 * getExportOutputSize (E23): the size an export of `maxSide` and the canvas in
 * `framing` has for the clip of the buffer, from the function that sizes the
 * export's encoder.
 */
- (void)getExportOutputSize:(NSString *)bufferId
                    options:(NSDictionary *)options
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject {
  EnsureVideoInit();
  id ms = [options isKindOfClass:[NSDictionary class]] ? options[@"maxSide"] : nil;
  const int maxSide = [ms respondsToSelector:@selector(intValue)] ? [ms intValue] : 0;
  int w = 0;
  int h = 0;
  auto st = sherpa_onnx::video::ComputeExportOutputSize(
      bufferId ? [bufferId UTF8String] : "", maxSide, FramingFromOptions(options), &w, &h);
  if (!st.ok) {
    reject([NSString stringWithUTF8String:st.errorCode.c_str()],
           [NSString stringWithUTF8String:st.errorMessage.c_str()], nil);
    return;
  }
  resolve(@{@"width" : @(w), @"height" : @(h)});
}

/**
 * exportVideoFrame (G5): the composited still at `ptsUs` on the output
 * timeline of a composition (segments `[from, to, blank]` triples or fromUs /
 * toUs, overlays, maxSide), rendered on the GPU into a new image buffer.
 */
- (void)renderVideoFrame:(NSString *)bufferId
                   ptsUs:(double)ptsUs
                 options:(NSDictionary *)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  EnsureVideoInit();
  sherpa_onnx::video::VideoExportOptions opts;
  auto num = ^double(NSDictionary *d, NSString *key, double def) {
    id v = d[key];
    return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : def;
  };
  opts.fromUs = static_cast<int64_t>(num(options, @"fromUs", 0));
  opts.toUs = static_cast<int64_t>(num(options, @"toUs", -1));
  opts.maxSide = static_cast<int>(num(options, @"maxSide", 0));
  opts.framing = FramingFromOptions(options);
  opts.decodePolicy = PolicyFromDict(options, @"decodePolicy");
  NSArray *segments = [options[@"segments"] isKindOfClass:[NSArray class]]
                          ? options[@"segments"]
                          : nil;
  if (segments.count % 3 != 0) {
    reject(@"VIDEO_INVALID_ARGUMENT", @"segment array", nil);
    return;
  }
  for (NSUInteger i = 0; i + 2 < segments.count; i += 3) {
    sherpa_onnx::video::ExportRange r;
    r.fromUs = [segments[i] longLongValue];
    r.toUs = [segments[i + 1] longLongValue];
    r.blankUs = [segments[i + 2] longLongValue];
    opts.segments.push_back(r);
  }
  NSMutableArray<FileIOReadHandle *> *overlayHandles = [NSMutableArray array];
  NSArray *overlays = [options[@"overlays"] isKindOfClass:[NSArray class]]
                          ? options[@"overlays"]
                          : nil;
  for (NSUInteger i = 0; i < overlays.count; ++i) {
    NSDictionary *o = [overlays[i] isKindOfClass:[NSDictionary class]] ? overlays[i] : nil;
    NSDictionary *image = [o[@"image"] isKindOfClass:[NSDictionary class]] ? o[@"image"] : nil;
    NSString *oCode = nil;
    NSString *oMsg = nil;
    FileIOReadHandle *rh =
        image ? [FileIOResolver resolveSource:image error:&oCode message:&oMsg] : nil;
    NSString *imagePath =
        rh ? [FileIOResolver demuxableFilePathFromHandle:rh
                                                  source:image
                                                   error:&oCode
                                                 message:&oMsg]
           : nil;
    if (imagePath.length == 0) {
      [rh cleanup];
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      reject(oCode ?: @"VIDEO_INVALID_ARGUMENT",
             oMsg ?: [NSString stringWithFormat:@"overlay %lu: image is required",
                                                (unsigned long)i],
             nil);
      return;
    }
    [overlayHandles addObject:rh];
    sherpa_onnx::video::ExportOverlaySpec spec;
    spec.imagePath = [imagePath UTF8String];
    spec.fromUs = static_cast<int64_t>(num(o, @"fromUs", 0));
    spec.toUs = static_cast<int64_t>(num(o, @"toUs", 0));
    spec.x = num(o, @"x", 0);
    spec.y = num(o, @"y", 0);
    spec.w = num(o, @"w", 1);
    spec.h = num(o, @"h", 1);
    spec.opacity = num(o, @"opacity", 1);
    opts.overlays.push_back(std::move(spec));
  }
  {
    NSString *tCode = nil;
    NSString *tMsg = nil;
    NSString *json = VideoTextsJson(options[@"texts"], overlayHandles, &tCode, &tMsg);
    if (json == nil) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      reject(tCode, tMsg, nil);
      return;
    }
    opts.textsJson = [json UTF8String];
    NSString *cjson = SherpaVideoCompositionJson(options[@"composition"], overlayHandles, &tCode, &tMsg);
    if (cjson == nil) {
      for (FileIOReadHandle *h in overlayHandles) [h cleanup];
      reject(tCode, tMsg, nil);
      return;
    }
    opts.compositionJson = [cjson UTF8String];
  }
  std::string idStr = bufferId ? [bufferId UTF8String] : "";
  const int64_t pts = static_cast<int64_t>(ptsUs);
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    sherpa_onnx::video::VideoExportOptions mutOpts = opts;
    std::string imageId;
    auto st = sherpa_onnx::video::RenderGpuExportStill(idStr, pts, mutOpts, &imageId);
    for (FileIOReadHandle *h in overlayHandles) [h cleanup];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!st.ok) {
        reject([NSString stringWithUTF8String:st.errorCode.c_str()],
               [NSString stringWithUTF8String:st.errorMessage.c_str()], nil);
        return;
      }
      resolve(@{@"imageBufferId" : [NSString stringWithUTF8String:imageId.c_str()]});
    });
  });
}

/**
 * renderVideoThumbnails (G6): the composition's frames at `timesUs`, small, on
 * the GPU into one image buffer (frame i = thumbnail i).
 */
- (void)renderVideoThumbnails:(NSString *)bufferId
                      timesUs:(NSArray *)timesUs
                      options:(NSDictionary *)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject {
  EnsureVideoInit();
  sherpa_onnx::video::VideoExportOptions opts;
  auto num = ^double(NSDictionary *d, NSString *key, double def) {
    id v = d[key];
    return [v respondsToSelector:@selector(doubleValue)] ? [v doubleValue] : def;
  };
  opts.fromUs = static_cast<int64_t>(num(options, @"fromUs", 0));
  opts.toUs = static_cast<int64_t>(num(options, @"toUs", -1));
  opts.maxSide = static_cast<int>(num(options, @"maxSide", 160));
  opts.framing = FramingFromOptions(options);
  opts.decodePolicy = PolicyFromDict(options, @"decodePolicy");
  NSArray *segments = [options[@"segments"] isKindOfClass:[NSArray class]]
                          ? options[@"segments"]
                          : nil;
  if (segments.count % 3 != 0) {
    reject(@"VIDEO_INVALID_ARGUMENT", @"segment array", nil);
    return;
  }
  for (NSUInteger i = 0; i + 2 < segments.count; i += 3) {
    sherpa_onnx::video::ExportRange r;
    r.fromUs = [segments[i] longLongValue];
    r.toUs = [segments[i + 1] longLongValue];
    r.blankUs = [segments[i + 2] longLongValue];
    opts.segments.push_back(r);
  }
  std::vector<int64_t> times;
  for (id t in timesUs) {
    if ([t respondsToSelector:@selector(longLongValue)]) times.push_back([t longLongValue]);
  }
  NSMutableArray<FileIOReadHandle *> *thumbHandles = [NSMutableArray array];
  {
    NSString *cCode = nil;
    NSString *cMsg = nil;
    NSString *cjson = SherpaVideoCompositionJson(options[@"composition"], thumbHandles, &cCode, &cMsg);
    if (cjson == nil) {
      for (FileIOReadHandle *h in thumbHandles) [h cleanup];
      reject(cCode, cMsg, nil);
      return;
    }
    opts.compositionJson = [cjson UTF8String];
  }
  std::string idStr = bufferId ? [bufferId UTF8String] : "";
  dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
    sherpa_onnx::video::VideoExportOptions mutOpts = opts;
    sherpa_onnx::video::GpuThumbnails th;
    auto st = sherpa_onnx::video::RenderGpuThumbnails(idStr, times, mutOpts, &th);
    for (FileIOReadHandle *h in thumbHandles) [h cleanup];
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!st.ok) {
        reject([NSString stringWithUTF8String:st.errorCode.c_str()],
               [NSString stringWithUTF8String:st.errorMessage.c_str()], nil);
        return;
      }
      NSMutableArray *frames = [NSMutableArray arrayWithCapacity:th.outPtsUs.size()];
      for (size_t i = 0; i < th.outPtsUs.size(); ++i) {
        [frames addObject:@{
          @"outPtsUs" : @(th.outPtsUs[i]),
          @"sourceFrameIndex" : @(th.sourceFrames[i]),
          @"sourcePtsUs" : @(th.sourcePtsUs[i]),
        }];
      }
      resolve(@{
        @"imageBufferId" : [NSString stringWithUTF8String:th.imageBufferId.c_str()],
        @"width" : @(th.width),
        @"height" : @(th.height),
        @"renderer" : [NSString stringWithUTF8String:th.renderer.c_str()],
        @"decodePath" : [NSString stringWithUTF8String:th.decodePath.c_str()],
        @"renderMs" : @(th.renderMs),
        @"frames" : frames,
      });
    });
  });
}

@end
