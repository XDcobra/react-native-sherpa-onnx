// Audio peaks (E11): the iOS bridge. The request is a small dictionary (the
// source and a few numbers); file sources are resolved to paths here,
// everything else happens in the shared C++ side (android/src/main/cpp/video/peaks).

#import "SherpaOnnx.h"
#import "../fileio/FileIOResolver.h"

#include "SoCancel.h"
#include "peaks/PeaksBridge.h"
#include "peaks/PeaksFile.h"

#include <string>
#include <vector>

namespace peaksbridge = sherpa_onnx::video::peaks::bridge;

namespace {

dispatch_queue_t PeaksQueue() {
  static dispatch_queue_t q;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    q = dispatch_queue_create("com.sherpaonnx.audiopeaks", DISPATCH_QUEUE_CONCURRENT);
    sherpa_onnx::video::peaks::InstallPeaksFileDecoder();
  });
  return q;
}

id JsonToId(const std::string &json) {
  NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
  id obj = [NSJSONSerialization JSONObjectWithData:data options:0 error:nil];
  return obj ?: @{};
}

void Settle(const std::string &json, RCTPromiseResolveBlock resolve,
            RCTPromiseRejectBlock reject) {
  NSDictionary *d = JsonToId(json);
  NSString *code = [d isKindOfClass:[NSDictionary class]] ? d[@"errorCode"] : nil;
  if (code.length > 0) {
    reject(code, d[@"message"] ?: code, nil);
  } else {
    resolve(d);
  }
}

/** A file source as a local path; a stream is copied to a temp file (`*temp` set). */
bool ResolveFile(NSDictionary *source, std::string *path, std::string *temp,
                 NSString **code, NSString **message) {
  NSString *errCode = nil;
  NSString *errMsg = nil;
  FileIOReadHandle *h = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
  if (h == nil) {
    *code = errCode ?: @"AUDIO_PEAKS_SOURCE_FAILED";
    *message = errMsg ?: @"file source";
    return false;
  }
  NSString *p = nil;
  if (h.isFilePath) {
    p = h.filePath;
  } else {
    p = [NSTemporaryDirectory()
        stringByAppendingPathComponent:[NSString stringWithFormat:@"peaks_src_%@",
                                                                  [[NSUUID UUID] UUIDString]]];
    NSOutputStream *os = [NSOutputStream outputStreamToFileAtPath:p append:NO];
    [os open];
    [h.stream open];
    uint8_t buf[65536];
    NSInteger n;
    while ((n = [h.stream read:buf maxLength:sizeof(buf)]) > 0) [os write:buf maxLength:n];
    [os close];
    [h.stream close];
    *temp = [p UTF8String];
  }
  [h cleanup];
  *path = [p UTF8String];
  return true;
}

}  // namespace

@implementation SherpaOnnx (AudioPeaks)

- (void)computeAudioPeaks:(NSDictionary *)request
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  dispatch_async(PeaksQueue(), ^{
    NSArray *numbers = [request[@"numbers"] isKindOfClass:[NSArray class]] ? request[@"numbers"] : nil;
    if (numbers == nil || ![request[@"kind"] isKindOfClass:[NSNumber class]]) {
      reject(@"AUDIO_PEAKS_INVALID_ARGUMENT", @"peaks request is incomplete", nil);
      return;
    }
    const int kind = [request[@"kind"] intValue];
    std::vector<double> n;
    for (id v in numbers) n.push_back([v doubleValue]);
    NSString *refStr = [request[@"ref"] isKindOfClass:[NSString class]] ? request[@"ref"] : @"";
    std::string ref = [refStr UTF8String];
    NSString *opStr =
        [request[@"operationId"] isKindOfClass:[NSString class]] ? request[@"operationId"] : @"";
    std::string temp;
    if (kind == 1) {
      NSDictionary *file = [request[@"file"] isKindOfClass:[NSDictionary class]] ? request[@"file"] : nil;
      if (file == nil) {
        reject(@"AUDIO_PEAKS_INVALID_ARGUMENT", @"file source missing", nil);
        return;
      }
      NSString *code = nil;
      NSString *message = nil;
      if (!ResolveFile(file, &ref, &temp, &code, &message)) {
        reject(code, message, nil);
        return;
      }
    }
    const std::string json = peaksbridge::Compute(kind, ref, n, [opStr UTF8String]);
    if (!temp.empty()) {
      [[NSFileManager defaultManager] removeItemAtPath:[NSString stringWithUTF8String:temp.c_str()]
                                                 error:nil];
    }
    Settle(json, resolve, reject);
  });
}

- (void)renderAudioPeaksImage:(NSString *)peaksId
                     numbers:(NSArray *)numbers
                   waveColor:(NSString *)waveColor
             backgroundColor:(NSString *)backgroundColor
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject {
  const std::string pid = peaksId ? [peaksId UTF8String] : "";
  const std::string wave = waveColor ? [waveColor UTF8String] : "";
  const std::string back = backgroundColor ? [backgroundColor UTF8String] : "";
  std::vector<double> n;
  for (id v in numbers) n.push_back([v doubleValue]);
  dispatch_async(PeaksQueue(), ^{
    Settle(peaksbridge::RenderImage(pid, n, wave, back), resolve, reject);
  });
}

- (void)cancelAudioPeaks:(NSString *)operationId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject {
  sherpaonnx::cancel::Cancel(operationId ? [operationId UTF8String] : "");
  resolve(nil);
}

- (void)destroyAudioPeaks:(NSString *)peaksId
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject {
  (void)peaksbridge::Release(peaksId ? [peaksId UTF8String] : "");
  resolve(nil);
}

- (void)getAudioPeaksStats:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject {
  Settle(peaksbridge::Stats(), resolve, reject);
}

@end
