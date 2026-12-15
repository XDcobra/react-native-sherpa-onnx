// Exercise the production bridge and delegate with a real NSURLSession. Only
// React Native and the HTTP transport are replaced in this test executable.
#include <gtest/gtest.h>
#import "SherpaOnnx.h"

@interface SherpaOnnx (DownloadState)
+ (void)removeForegroundDownloadState:(NSString *)downloadId;
@end

#import "SherpaOnnx+ForegroundDownload.mm"

@implementation SherpaOnnx
- (void)sendEventWithName:(NSString *)name body:(NSDictionary *)body {}
@end

@interface RangeProtocol : NSURLProtocol
@end

@implementation RangeProtocol
+ (BOOL)canInitWithRequest:(NSURLRequest *)request {
  return [request.URL.scheme isEqualToString:@"fixture"];
}

+ (NSURLRequest *)canonicalRequestForRequest:(NSURLRequest *)request {
  return request;
}

- (void)startLoading {
  EXPECT_TRUE([[self.request valueForHTTPHeaderField:@"Range"] isEqualToString:@"bytes=3-"]);
  NSInteger status = self.request.URL.lastPathComponent.integerValue;
  NSMutableDictionary *headers = [@{@"Content-Length" : @"5"} mutableCopy];
  headers[@"Content-Range"] = [self.request valueForHTTPHeaderField:@"Fixture-Range"];
  NSHTTPURLResponse *response = [[NSHTTPURLResponse alloc] initWithURL:self.request.URL
                                                          statusCode:status
                                                         HTTPVersion:@"HTTP/1.1"
                                                        headerFields:headers];
  [self.client URLProtocol:self didReceiveResponse:response cacheStoragePolicy:NSURLCacheStorageNotAllowed];
  [self.client URLProtocol:self didLoadData:[@"fresh" dataUsingEncoding:NSUTF8StringEncoding]];
  [self.client URLProtocolDidFinishLoading:self];
}

- (void)stopLoading {}
@end

@interface DownloadSink : SherpaOnnx
@property(nonatomic, strong) dispatch_semaphore_t terminal;
@property(nonatomic, strong) NSDictionary *event;
@property(nonatomic, weak) NSURLSession *session;
@property(nonatomic, weak) SherpaForegroundDownloadState *state;
@end

@implementation DownloadSink
- (NSURLSessionConfiguration *)so_foregroundDownloadConfiguration {
  NSURLSessionConfiguration *config = [NSURLSessionConfiguration ephemeralSessionConfiguration];
  config.protocolClasses = @[ RangeProtocol.class ];
  return config;
}

- (void)sendEventWithName:(NSString *)name body:(NSDictionary *)body {
  if (![name hasSuffix:@"Error"] && ![name hasSuffix:@"Complete"]) return;
  EXPECT_FALSE(gForegroundDownloads[body[@"id"]]);
  EXPECT_FALSE(self.event);
  self.event = body;
  dispatch_semaphore_signal(self.terminal);
}
@end

namespace {
void RunDownload(int status, NSString *range, NSString *expected, int errorCode) {
  @autoreleasepool {
    NSString *key = NSUUID.UUID.UUIDString;
    NSString *file = [NSFileManager.defaultManager.currentDirectoryPath stringByAppendingPathComponent:key];
    ASSERT_TRUE([@"abc" writeToFile:file atomically:NO encoding:NSUTF8StringEncoding error:nil]);
    DownloadSink *sink = [DownloadSink new];
    sink.terminal = dispatch_semaphore_create(0);
    NSString *url = [NSString stringWithFormat:@"fixture://test/%d", status];
    NSDictionary *headers = range ? @{@"Fixture-Range" : range} : @{};
    [sink startForegroundDownload:key url:url destination:file headers:headers resolve:^(id) {
      sink.state = gForegroundDownloads[key];
      sink.session = sink.state.session;
      EXPECT_TRUE(sink.state && sink.session);
    } reject:^(NSString *, NSString *, NSError *) {
      ADD_FAILURE() << "Download did not start";
      dispatch_semaphore_signal(sink.terminal);
    }];
    ASSERT_EQ(dispatch_semaphore_wait(sink.terminal, dispatch_time(DISPATCH_TIME_NOW, 5 * NSEC_PER_SEC)), 0);
    ASSERT_TRUE(sink.event);
    EXPECT_EQ([sink.event[@"errorCode"] intValue], errorCode);
    if (!errorCode) {
      EXPECT_EQ([sink.event[@"bytesDownloaded"] integerValue], expected.length);
      EXPECT_EQ([sink.event[@"bytesTotal"] integerValue], expected.length);
    }
    NSString *actual = [NSString stringWithContentsOfFile:file encoding:NSUTF8StringEncoding error:nil];
    EXPECT_TRUE([actual isEqualToString:expected]);
    [NSFileManager.defaultManager removeItemAtPath:file error:nil];

    // Session invalidation and delegate release are asynchronous.
    for (int i = 0; i < 200; ++i) {
      @autoreleasepool {
        if (!sink.state && !sink.session) break;
      }
      [NSThread sleepForTimeInterval:0.01];
    }
    EXPECT_FALSE(sink.state);
    EXPECT_FALSE(sink.session);
  }
}
}  // namespace

TEST(ForegroundDownload, IgnoredRangeRestartsAndReleasesSession) {
  RunDownload(200, nil, @"fresh", 0);
}

TEST(ForegroundDownload, PartialResponseAppendsAtOffset) {
  RunDownload(206, @"bytes 3-7/8", @"abcfresh", 0);
}

TEST(ForegroundDownload, HttpFailureReleasesSession) {
  RunDownload(404, nil, @"abc", 404);
}

TEST(ForegroundDownload, RestartWithExact416LengthCompletes) {
  RunDownload(416, @"bytes */3", @"abc", 0);
}

TEST(ForegroundDownload, Invalid416LeavesFileAndReportsError) {
  RunDownload(416, nil, @"abc", 416);
  for (NSString *header in @[@"bytes */2", @"bytes */4", @"bytes 0-2/3", @"bytes */3x",
                             @"bytes */9223372036854775808"]) {
    RunDownload(416, header, @"abc", 416);
  }
}
