#import <Foundation/Foundation.h>
#import <UIKit/UIKit.h>
#import <dispatch/dispatch.h>

#import "VideoMemoryPressure.h"

#include "VideoRegistry.h"

#if !TARGET_OS_OSX

using sherpa_onnx::video::MemoryPressureLevel;
using sherpa_onnx::video::VideoRegistry;

@interface SherpaVideoMemoryPressure : NSObject
@end

static void (^gHandler)(NSDictionary *) = nil;

static NSDictionary *PayloadFor(NSString *source, id platformLevel,
                                const sherpa_onnx::video::MemoryPressureReport &r) {
  return @{
    @"platform" : @"ios",
    @"source" : source,
    @"platformLevel" : platformLevel,
    @"timestampMs" : @((int64_t)([[NSDate date] timeIntervalSince1970] * 1000.0)),
    @"native" : @{
      @"frameCacheBytesBefore" : @(r.frameCacheBytesBefore),
      @"frameCacheBytesAfter" : @(r.frameCacheBytesAfter),
      @"videoBuffers" : @(r.videoBuffers),
      @"decodeSessionsDropped" : @(r.decodeSessionsDropped),
      @"idleDecodersClosed" : @(r.idleDecodersClosed),
      @"budgetUsedBytes" : @(r.budgetUsedBytes),
      @"budgetLimitBytes" : @(r.budgetLimitBytes),
    },
  };
}

static void Apply(MemoryPressureLevel level, NSString *source, id platformLevel) {
  const auto report = VideoRegistry::Instance().OnMemoryPressure(level);
  void (^handler)(NSDictionary *) = gHandler;
  if (handler != nil) {
    NSMutableDictionary *p =
        [PayloadFor(source, platformLevel, report) mutableCopy];
    p[@"native"] = [p[@"native"] mutableCopy];
    ((NSMutableDictionary *)p[@"native"])[@"critical"] =
        @(level == MemoryPressureLevel::Critical);
    handler(p);
  }
}

@implementation SherpaVideoMemoryPressure {
  dispatch_source_t _src;
}

+ (instancetype)shared {
  static SherpaVideoMemoryPressure *inst;
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    inst = [[SherpaVideoMemoryPressure alloc] init];
  });
  return inst;
}

- (instancetype)init {
  if ((self = [super init])) {
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserver:self
           selector:@selector(onWarning)
               name:UIApplicationDidReceiveMemoryWarningNotification
             object:nil];
    _src = dispatch_source_create(DISPATCH_SOURCE_TYPE_MEMORYPRESSURE, 0,
                                  DISPATCH_MEMORYPRESSURE_WARN |
                                      DISPATCH_MEMORYPRESSURE_CRITICAL,
                                  dispatch_get_main_queue());
    dispatch_source_set_event_handler(_src, ^{
      unsigned long data = dispatch_source_get_data(self->_src);
      const bool critical = (data & DISPATCH_MEMORYPRESSURE_CRITICAL) != 0;
      Apply(critical ? MemoryPressureLevel::Critical
                     : MemoryPressureLevel::Moderate,
            @"dispatchSource", critical ? @"critical" : @"warn");
    });
    dispatch_resume(_src);
  }
  return self;
}

- (void)onWarning {
  Apply(MemoryPressureLevel::Critical, @"memoryWarning", @"warning");
}

@end

void SherpaVideoInstallMemoryPressureObserver(void) {
  (void)[SherpaVideoMemoryPressure shared];
}

void SherpaMemoryPressureSetHandler(void (^handler)(NSDictionary *payload)) {
  gHandler = [handler copy];
}

#else

void SherpaVideoInstallMemoryPressureObserver(void) {}

void SherpaMemoryPressureSetHandler(void (^handler)(NSDictionary *payload)) {}

#endif
