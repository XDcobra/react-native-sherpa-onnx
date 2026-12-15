/**
 * Foreground HTTP downloads with HTTP Range resume (pause, app restart, partial files on disk).
 */

#import "SherpaOnnx.h"
#import <React/RCTLog.h>
#include <errno.h>

static const NSTimeInterval kConnectTimeout = 30.0;
static const NSTimeInterval kReadTimeout = 120.0;
static const NSTimeInterval kProgressMinInterval = 0.2;

// Reserve negative errno values for local file failures on both platforms.
static int DownloadFileErrorCode(NSError *error)
{
  for (int depth = 0; error && depth < 16; ++depth) {
    if (([error.domain isEqualToString:NSCocoaErrorDomain] && error.code == NSFileWriteOutOfSpaceError) ||
        ([error.domain isEqualToString:NSPOSIXErrorDomain] && error.code == ENOSPC)) {
      return -ENOSPC;
    }
    error = error.userInfo[NSUnderlyingErrorKey];
  }
  return -1;
}

// A restarted task has no previous response length. Only a complete
// unsatisfied byte range can establish it, never the length of the 416 body.
static int64_t UnsatisfiedRangeLength(NSString *header)
{
  NSString *range = [header stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceCharacterSet]];
  if (![range.lowercaseString hasPrefix:@"bytes */"]) return -1;
  int64_t length = 0;
  for (NSUInteger i = [@"bytes */" length]; i < range.length; ++i) {
    int digit = [range characterAtIndex:i] - '0';
    if (digit < 0 || digit > 9 || length > (INT64_MAX - digit) / 10) return -1;
    length = length * 10 + digit;
  }
  return length;
}

@interface SherpaForegroundDownloadState : NSObject <NSURLSessionDataDelegate>
@property (nonatomic, copy) NSString *downloadId;
@property (nonatomic, copy) NSURL *url;
@property (nonatomic, copy) NSString *destination;
@property (nonatomic, copy) NSDictionary<NSString *, NSString *> *headers;
@property (atomic, assign) BOOL cancelled;
@property (atomic, assign) BOOL paused;
@property (nonatomic, assign) int64_t bytesDownloaded;
@property (nonatomic, assign) int64_t bytesTotal;
@property (nonatomic, assign) BOOL hasReportedBegin;
@property (nonatomic, weak) SherpaOnnx *eventModule;
@property (nonatomic, strong) NSURLSession *session;
@property (nonatomic, strong) NSURLSessionDataTask *task;
@property (nonatomic, strong) NSFileHandle *fileHandle;
@property (nonatomic, assign) NSTimeInterval lastProgressEmit;
@end

@implementation SherpaForegroundDownloadState

- (instancetype)init
{
  self = [super init];
  if (self) {
    _cancelled = NO;
    _paused = NO;
    _bytesDownloaded = 0;
    _bytesTotal = -1;
    _hasReportedBegin = NO;
    _lastProgressEmit = 0;
  }
  return self;
}

- (void)invalidateSession
{
  [_task cancel];
  _task = nil;
  [_session invalidateAndCancel];
  _session = nil;
  @try {
    [_fileHandle closeAndReturnError:nil];
  } @catch (__unused NSException *e) {
  }
  _fileHandle = nil;
}

- (void)emitBegin
{
  if (!_eventModule || _hasReportedBegin) {
    return;
  }
  _hasReportedBegin = YES;
  [self.eventModule sendEventWithName:@"sherpaForegroundDownloadBegin"
                                 body:@{
                                   @"id" : self.downloadId ?: @"",
                                   @"expectedBytes" : @((double)self.bytesTotal),
                                   @"headers" : @{},
                                 }];
}

- (void)maybeEmitProgress
{
  if (!_eventModule) {
    return;
  }
  NSTimeInterval now = [NSDate date].timeIntervalSince1970;
  if (now - _lastProgressEmit < kProgressMinInterval) {
    return;
  }
  _lastProgressEmit = now;
  [self.eventModule sendEventWithName:@"sherpaForegroundDownloadProgress"
                                 body:@{
                                   @"id" : self.downloadId ?: @"",
                                   @"bytesDownloaded" : @((double)_bytesDownloaded),
                                   @"bytesTotal" : @((double)_bytesTotal),
                                 }];
}

- (void)emitComplete
{
  if (!_eventModule) {
    return;
  }
  [self.eventModule sendEventWithName:@"sherpaForegroundDownloadComplete"
                                 body:@{
                                   @"id" : self.downloadId ?: @"",
                                   @"location" : self.destination ?: @"",
                                   @"bytesDownloaded" : @((double)_bytesDownloaded),
                                   @"bytesTotal" : @((double)_bytesTotal),
                                 }];
}

// Delegate callbacks and bridge operations share the serial download queue.
// Always invalidate and remove state, even if the event module was released.
- (void)emitError:(NSString *)message code:(int)code
{
  [self invalidateSession];
  [SherpaOnnx removeForegroundDownloadState:self.downloadId];
  if (!_eventModule) {
    return;
  }
  [self.eventModule sendEventWithName:@"sherpaForegroundDownloadError"
                                 body:@{
                                   @"id" : self.downloadId ?: @"",
                                   @"error" : message ?: @"Unknown error",
                                   @"errorCode" : @(code),
                                 }];
}

- (void)finishDownload
{
  NSError *error = nil;
  if (_fileHandle && ![_fileHandle closeAndReturnError:&error]) {
    _fileHandle = nil;
    [self emitError:error.localizedDescription ?: @"Close failed" code:DownloadFileErrorCode(error)];
    return;
  }
  _fileHandle = nil;
  if (_bytesDownloaded <= 0 || (_bytesTotal >= 0 && _bytesDownloaded != _bytesTotal)) {
    [self emitError:@"Downloaded size does not match expected length" code:-1];
    return;
  }

  [_session finishTasksAndInvalidate];
  _session = nil;
  _task = nil;
  [SherpaOnnx removeForegroundDownloadState:self.downloadId];
  [self emitComplete];
}

- (BOOL)openDestination:(NSError **)error
{
  NSFileManager *fm = [NSFileManager defaultManager];
  if (_bytesDownloaded == 0 && ![fm fileExistsAtPath:self.destination] &&
      ![[NSData data] writeToFile:self.destination options:NSDataWritingWithoutOverwriting error:error]) {
    return NO;
  }
  _fileHandle = [NSFileHandle fileHandleForWritingToURL:[NSURL fileURLWithPath:self.destination] error:error];
  if (!_fileHandle) {
    return NO;
  }
  if (_bytesDownloaded == 0) {
    return [_fileHandle truncateAtOffset:0 error:error];
  }
  unsigned long long offset = 0;
  return [_fileHandle seekToEndReturningOffset:&offset error:error] &&
         offset == (unsigned long long)_bytesDownloaded;
}

#pragma mark - NSURLSessionDataDelegate

- (void)URLSession:(NSURLSession *)session
              dataTask:(NSURLSessionDataTask *)dataTask
    didReceiveResponse:(NSURLResponse *)response
     completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler
{
  if (session != _session || dataTask != _task || self.cancelled || self.paused) {
    completionHandler(NSURLSessionResponseCancel);
    return;
  }

  if (![response isKindOfClass:[NSHTTPURLResponse class]]) {
    completionHandler(NSURLSessionResponseCancel);
    [self emitError:@"Expected an HTTP response" code:-1];
    return;
  }
  NSHTTPURLResponse *http = (NSHTTPURLResponse *)response;
  NSInteger status = http.statusCode;
  if (status == 200) {
    if (_bytesDownloaded > 0) {
      RCTLogWarn(@"[ForegroundDownload] Server returned 200 instead of 206; restarting %@",
                 self.downloadId);
    }
    _bytesDownloaded = 0;
    _bytesTotal = response.expectedContentLength;
  } else if (status == 206) {
    NSString *contentRange = [http valueForHTTPHeaderField:@"Content-Range"];
    NSScanner *range = [NSScanner scannerWithString:contentRange ?: @""];
    range.caseSensitive = NO;
    long long offset = 0;
    if (![range scanString:@"bytes" intoString:nil] || ![range scanLongLong:&offset] ||
        offset != _bytesDownloaded || ![range scanString:@"-" intoString:nil]) {
      completionHandler(NSURLSessionResponseCancel);
      [self emitError:@"Unexpected download range" code:206];
      return;
    }
    int64_t total = [[contentRange componentsSeparatedByString:@"/"].lastObject longLongValue];
    if (total > 0) {
      _bytesTotal = total;
    } else if (response.expectedContentLength > 0 &&
               response.expectedContentLength <= INT64_MAX - _bytesDownloaded) {
      _bytesTotal = _bytesDownloaded + response.expectedContentLength;
    }
  } else if (status == 416) {
    NSDictionary *attrs =
      [[NSFileManager defaultManager] attributesOfItemAtPath:self.destination error:nil];
    completionHandler(NSURLSessionResponseCancel);
    int64_t total = UnsatisfiedRangeLength([http valueForHTTPHeaderField:@"Content-Range"]);
    if (total > 0 && [attrs.fileType isEqualToString:NSFileTypeRegular] &&
        [attrs fileSize] == (unsigned long long)total) {
      _bytesTotal = total;
      _bytesDownloaded = total;
      [self finishDownload];
    } else {
      [self emitError:@"Range not satisfiable" code:416];
    }
    return;
  } else {
    completionHandler(NSURLSessionResponseCancel);
    [self emitError:[NSString stringWithFormat:@"HTTP %ld", (long)status] code:(int)status];
    return;
  }

  NSError *openError = nil;
  if (![self openDestination:&openError]) {
    completionHandler(NSURLSessionResponseCancel);
    [self emitError:@"Cannot open download destination" code:DownloadFileErrorCode(openError)];
    return;
  }
  [self emitBegin];
  completionHandler(NSURLSessionResponseAllow);
}

- (void)URLSession:(NSURLSession *)session
          dataTask:(NSURLSessionDataTask *)dataTask
    didReceiveData:(NSData *)data
{
  if (session != _session || dataTask != _task || self.cancelled || self.paused) {
    return;
  }
  NSError *error = nil;
  @try {
    if (![_fileHandle writeData:data error:&error]) {
      [self emitError:error.localizedDescription ?: @"Write failed" code:DownloadFileErrorCode(error)];
      return;
    }
  } @catch (NSException *exception) {
    [self emitError:exception.reason ?: @"Write failed" code:-1];
    return;
  }
  _bytesDownloaded += (int64_t)data.length;
  [self maybeEmitProgress];
}

- (void)URLSession:(NSURLSession *)session
              task:(NSURLSessionTask *)task
didCompleteWithError:(NSError *)error
{
  if (session != _session || task != _task || self.paused || self.cancelled) {
    return;
  }
  if (error) {
    [self emitError:error.localizedDescription ?: @"Download failed" code:(int)error.code];
    return;
  }
  [self finishDownload];
}

@end

#pragma mark - SherpaOnnx category

static NSMutableDictionary<NSString *, SherpaForegroundDownloadState *> *gForegroundDownloads;
static dispatch_queue_t gForegroundDownloadQueue;

@implementation SherpaOnnx (ForegroundDownload)

+ (void)load
{
  gForegroundDownloads = [NSMutableDictionary new];
  gForegroundDownloadQueue =
    dispatch_queue_create("com.sherpaonnx.foregroundDownload", DISPATCH_QUEUE_SERIAL);
}

+ (void)removeForegroundDownloadState:(NSString *)downloadId
{
  if (!downloadId) {
    return;
  }
  dispatch_assert_queue(gForegroundDownloadQueue);
  [gForegroundDownloads removeObjectForKey:downloadId];
}

- (NSDictionary<NSString *, NSString *> *)normalizedForegroundHeaders:
    (NSDictionary *)headers
{
  if (!headers || ![headers isKindOfClass:[NSDictionary class]]) {
    return @{};
  }
  NSMutableDictionary<NSString *, NSString *> *out = [NSMutableDictionary new];
  for (id key in headers) {
    id val = headers[key];
    if ([key isKindOfClass:[NSString class]] && [val isKindOfClass:[NSString class]]) {
      out[(NSString *)key] = (NSString *)val;
    }
  }
  return out;
}

- (void)startForegroundDownload:(NSString *)downloadId
                            url:(NSString *)url
                    destination:(NSString *)destination
                        headers:(NSDictionary *)headers
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  if (downloadId.length == 0 || url.length == 0 || destination.length == 0) {
    reject(@"DOWNLOAD_INVALID_ARGUMENT", @"id, url and destination are required", nil);
    return;
  }

  NSURL *downloadURL = [NSURL URLWithString:url];
  if (!downloadURL) {
    reject(@"DOWNLOAD_INVALID_URL", @"Invalid download URL", nil);
    return;
  }

  NSString *destDir = [destination stringByDeletingLastPathComponent];
  [[NSFileManager defaultManager] createDirectoryAtPath:destDir
                            withIntermediateDirectories:YES
                                             attributes:nil
                                                  error:nil];

  dispatch_async(gForegroundDownloadQueue, ^{
    SherpaForegroundDownloadState *existing = gForegroundDownloads[downloadId];
    if (existing) {
      existing.cancelled = YES;
      [existing invalidateSession];
      [gForegroundDownloads removeObjectForKey:downloadId];
    }

    SherpaForegroundDownloadState *state = [SherpaForegroundDownloadState new];
    state.downloadId = downloadId;
    state.url = downloadURL;
    state.destination = destination;
    state.headers = [self normalizedForegroundHeaders:headers];
    state.eventModule = self;

    if ([[NSFileManager defaultManager] fileExistsAtPath:destination]) {
      NSDictionary *attrs =
        [[NSFileManager defaultManager] attributesOfItemAtPath:destination error:nil];
      int64_t diskBytes = (int64_t)[attrs fileSize];
      if (diskBytes > 0) {
        state.bytesDownloaded = diskBytes;
        state.hasReportedBegin = YES;
        RCTLogInfo(@"[ForegroundDownload] Resume from disk: %@ at %lld bytes",
                   downloadId,
                   diskBytes);
      }
    }

    gForegroundDownloads[downloadId] = state;
    [self runForegroundDownload:state];
    resolve(nil);
  });
}

- (NSURLSessionConfiguration *)so_foregroundDownloadConfiguration
{
  return [NSURLSessionConfiguration defaultSessionConfiguration];
}

- (void)runForegroundDownload:(SherpaForegroundDownloadState *)state
{
  NSMutableURLRequest *request =
    [NSMutableURLRequest requestWithURL:state.url
                            cachePolicy:NSURLRequestReloadIgnoringLocalCacheData
                        timeoutInterval:kReadTimeout];
  request.HTTPMethod = @"GET";
  for (NSString *key in state.headers) {
    [request setValue:state.headers[key] forHTTPHeaderField:key];
  }
  if (!state.headers[@"User-Agent"]) {
    [request setValue:@"react-native-sherpa-onnx/1.0" forHTTPHeaderField:@"User-Agent"];
  }

  int64_t startByte = state.bytesDownloaded;
  if (startByte > 0) {
    [request setValue:[NSString stringWithFormat:@"bytes=%lld-", startByte]
        forHTTPHeaderField:@"Range"];
  }

  NSURLSessionConfiguration *config = [self so_foregroundDownloadConfiguration];
  config.timeoutIntervalForRequest = kConnectTimeout;
  config.timeoutIntervalForResource = kReadTimeout * 10;

  NSOperationQueue *callbacks = [NSOperationQueue new];
  callbacks.maxConcurrentOperationCount = 1;
  callbacks.underlyingQueue = gForegroundDownloadQueue;
  state.session = [NSURLSession sessionWithConfiguration:config
                                                delegate:state
                                           delegateQueue:callbacks];
  state.task = [state.session dataTaskWithRequest:request];
  [state.task resume];
}

- (void)pauseForegroundDownload:(NSString *)downloadId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
  (void)reject;
  dispatch_async(gForegroundDownloadQueue, ^{
    SherpaForegroundDownloadState *state = gForegroundDownloads[downloadId];
    if (!state) {
      resolve(@NO);
      return;
    }
    state.paused = YES;
    [state invalidateSession];
    // Sync bytes from disk after pause
    NSDictionary *attrs =
      [[NSFileManager defaultManager] attributesOfItemAtPath:state.destination error:nil];
    state.bytesDownloaded = (int64_t)[attrs fileSize];
    resolve(@YES);
  });
}

- (void)resumeForegroundDownload:(NSString *)downloadId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  (void)reject;
  dispatch_async(gForegroundDownloadQueue, ^{
    SherpaForegroundDownloadState *state = gForegroundDownloads[downloadId];
    if (!state) {
      resolve(@NO);
      return;
    }
    if (!state.paused) {
      resolve(@YES);
      return;
    }
    state.paused = NO;
    state.eventModule = self;
    NSDictionary *attrs =
      [[NSFileManager defaultManager] attributesOfItemAtPath:state.destination error:nil];
    state.bytesDownloaded = (int64_t)[attrs fileSize];
    [self runForegroundDownload:state];
    resolve(@YES);
  });
}

- (void)cancelForegroundDownload:(NSString *)downloadId
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
  (void)reject;
  dispatch_async(gForegroundDownloadQueue, ^{
    SherpaForegroundDownloadState *state = gForegroundDownloads[downloadId];
    if (!state) {
      resolve(@NO);
      return;
    }
    state.cancelled = YES;
    [state invalidateSession];
    [gForegroundDownloads removeObjectForKey:downloadId];
    resolve(@YES);
  });
}

@end
