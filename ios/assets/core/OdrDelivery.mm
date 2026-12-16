#import "OdrDelivery.h"
#include <time.h>

static void *kOdrProgressKvoContext = &kOdrProgressKvoContext;

@interface SherpaOnnxOdrEnsureWaiter : NSObject
@property(nonatomic, copy) void (^resolve)(id);
@property(nonatomic, copy) void (^reject)(NSString *, NSString *, NSError *_Nullable);
@end

@implementation SherpaOnnxOdrEnsureWaiter
@end

// One watchdog for all ensure callers waiting on the same request.
@interface SherpaOnnxOdrWatchdog : NSObject
@property(nonatomic) NSTimeInterval timeout;
@property(nonatomic) double fraction;
@property(nonatomic) int64_t completedUnits;
@property(nonatomic) uint64_t lastProgressNs;
@property(nonatomic, copy) SherpaOnnxOdrProgressHandler progressHandler;
@end

@implementation SherpaOnnxOdrWatchdog
@end

// The main queue owns all mutable delivery state, including observer registration.
@interface SherpaOnnxOdrDelivery ()
@property(nonatomic, strong) NSMutableDictionary<NSString *, NSBundleResourceRequest *> *activeRequests;
@property(nonatomic, strong) NSMutableSet<NSString *> *accessingTags;
@property(nonatomic, strong) NSMutableDictionary<NSString *, NSError *> *lastErrors;
@property(nonatomic, strong) NSMutableDictionary<NSString *, NSMutableArray<SherpaOnnxOdrEnsureWaiter *> *> *ensureWaiters;
@property(nonatomic, strong) NSMutableDictionary<NSString *, SherpaOnnxOdrWatchdog *> *watchdogs;
@end

static const NSTimeInterval kOdrDefaultStallTimeoutSeconds = 60.0;

@implementation SherpaOnnxOdrDelivery

+ (instancetype)shared {
  static SherpaOnnxOdrDelivery *instance;
  static dispatch_once_t onceToken;
  dispatch_once(&onceToken, ^{
    instance = [[SherpaOnnxOdrDelivery alloc] init];
  });
  return instance;
}

- (instancetype)init {
  if (self = [super init]) {
    _activeRequests = [NSMutableDictionary dictionary];
    _accessingTags = [NSMutableSet set];
    _lastErrors = [NSMutableDictionary dictionary];
    _ensureWaiters = [NSMutableDictionary dictionary];
    _watchdogs = [NSMutableDictionary dictionary];
  }
  return self;
}

- (NSSet<NSString *> *)tagSetForName:(NSString *)tag {
  return [NSSet setWithObject:tag];
}

/// PAD parity: models path is available only while ODR access is held for the tag.
- (BOOL)hasOdrAccessForTag:(NSString *)tag {
  return [self.accessingTags containsObject:tag];
}

/// Xcode ODR layout: ship content lives under bundle subdirectory `{tag}/models/`.
static NSString *OdrBundleSubdirectoryForTag(NSString *tag) {
  return [NSString stringWithFormat:@"%@/models", tag];
}

static NSString *OdrModelsPathNotFoundMessage(NSString *tag) {
  return [NSString stringWithFormat:
               @"ODR tag \"%@\" access completed but %@/models was not found via bundle lookup. "
               @"Ship archives must live under %@/models/ in the ODR-tagged Xcode folder.",
               tag ?: @"",
               tag ?: @"",
               tag ?: @""];
}

static NSArray<NSString *> *OdrListDirectoryEntries(NSString *path, NSUInteger limit) {
  if (path.length == 0) {
    return @[];
  }
  NSArray<NSString *> *names =
      [[NSFileManager defaultManager] contentsOfDirectoryAtPath:path error:nil] ?: @[];
  if (names.count <= limit) {
    return names;
  }
  return [names subarrayWithRange:NSMakeRange(0, limit)];
}

static NSString *OdrExpectedModelsDirectoryForTag(NSString *tag, NSBundle *bundle) {
  NSString *resourcePath = [bundle resourcePath];
  if (tag.length == 0 || resourcePath.length == 0) {
    return nil;
  }
  return [resourcePath stringByAppendingPathComponent:OdrBundleSubdirectoryForTag(tag)];
}

/// Apple ODR: tagged folder path via bundle lookup (works when content lives in asset packs).
static NSString *OdrTaggedFolderPathForTag(NSString *tag, NSBundle *bundle) {
  if (tag.length == 0 || !bundle) {
    return nil;
  }
  return [bundle pathForResource:tag ofType:nil];
}

- (NSBundle *)bundleForTag:(NSString *)tag {
  NSBundleResourceRequest *request = self.activeRequests[tag];
  return request.bundle ?: [NSBundle mainBundle];
}

- (void)clearAccessForTag:(NSString *)tag {
  NSBundleResourceRequest *request = self.activeRequests[tag];
  [self stopObservingProgressForTag:tag];
  [self.activeRequests removeObjectForKey:tag];
  if ([self.accessingTags containsObject:tag]) {
    [self.accessingTags removeObject:tag];
    [request endAccessingResources];
  } else {
    [request.progress cancel];
  }
}

- (NSDictionary *)probeDictionaryForPath:(NSString *)path {
  NSFileManager *fm = [NSFileManager defaultManager];
  BOOL isDir = NO;
  BOOL exists = [fm fileExistsAtPath:path isDirectory:&isDir];
  NSMutableDictionary *probe = [NSMutableDictionary dictionary];
  probe[@"path"] = path ?: @"";
  probe[@"exists"] = @(exists);
  probe[@"isDirectory"] = @(exists && isDir);
  probe[@"entryCount"] = @0;
  probe[@"entries"] = @[];
  if (!exists || !isDir) {
    return probe;
  }
  NSArray<NSString *> *names = [fm contentsOfDirectoryAtPath:path error:nil] ?: @[];
  probe[@"entryCount"] = @(names.count);
  NSUInteger listLimit = MIN(names.count, (NSUInteger)32);
  probe[@"entries"] = [names subarrayWithRange:NSMakeRange(0, listLimit)];
  return probe;
}

/// Canonical `{tag}/models` on the ODR bundle (via pathForResource, not resourcePath string concat).
- (nullable NSString *)resolveModelsDirectoryForTag:(NSString *)tag
                                             bundle:(NSBundle *)bundle {
  if (tag.length == 0 || !bundle) {
    return nil;
  }
  NSString *tagFolder = OdrTaggedFolderPathForTag(tag, bundle);
  if (tagFolder.length == 0) {
    return nil;
  }
  NSString *modelsDir = [tagFolder stringByAppendingPathComponent:@"models"];
  BOOL isDir = NO;
  if ([[NSFileManager defaultManager] fileExistsAtPath:modelsDir isDirectory:&isDir] && isDir) {
    return modelsDir;
  }
  return nil;
}

/// Canonical models path while ODR access is held.
- (nullable NSString *)odrModelsDirectoryForTag:(NSString *)tag bundle:(NSBundle *)bundle {
  if (tag.length == 0 || !bundle || ![self hasOdrAccessForTag:tag]) {
    return nil;
  }
  return [self resolveModelsDirectoryForTag:tag bundle:bundle];
}

- (NSDictionary *)odrSnapshotForTag:(NSString *)tag bundle:(NSBundle *)bundle {
  dispatch_assert_queue(dispatch_get_main_queue());
  NSBundle *resolvedBundle = bundle ?: [NSBundle mainBundle];
  NSString *tagFolder = OdrTaggedFolderPathForTag(tag, resolvedBundle);
  NSString *expected =
      tagFolder.length > 0
          ? [tagFolder stringByAppendingPathComponent:@"models"]
          : OdrExpectedModelsDirectoryForTag(tag, resolvedBundle);
  NSString *resourcePath = [resolvedBundle resourcePath] ?: @"";
  NSMutableDictionary *snapshot = [NSMutableDictionary dictionary];
  snapshot[@"tag"] = tag ?: @"";
  snapshot[@"resolvedModelsPath"] =
      [self odrModelsDirectoryForTag:tag bundle:resolvedBundle] ?: [NSNull null];
#if DEBUG
  snapshot[@"bundlePath"] = [resolvedBundle bundlePath] ?: @"";
  snapshot[@"resourcePath"] = resourcePath;
  snapshot[@"expectedModelsPath"] = expected ?: @"";
  snapshot[@"tagFolderPath"] = tagFolder ?: @"";
  snapshot[@"bundleSubdirectory"] = OdrBundleSubdirectoryForTag(tag);
  snapshot[@"hasActiveRequest"] = @(self.activeRequests[tag] != nil);
  snapshot[@"isAccessingTag"] = @([self.accessingTags containsObject:tag]);
  snapshot[@"accessBundleIsMainBundle"] =
      @(resolvedBundle == [NSBundle mainBundle] || [[resolvedBundle bundlePath] isEqualToString:[[NSBundle mainBundle] bundlePath]]);
  snapshot[@"resourcePathEntries"] = OdrListDirectoryEntries(resourcePath, 24);
  snapshot[@"tagDirectoryProbe"] = [self probeDictionaryForPath:tagFolder];
  snapshot[@"directoryProbe"] = [self probeDictionaryForPath:expected];
#endif
  return snapshot;
}

- (void)logPathResolutionFailureForTag:(NSString *)tag
                                bundle:(NSBundle *)bundle
                               request:(NSBundleResourceRequest *_Nullable)request {
  NSBundle *mainBundle = [NSBundle mainBundle];
  NSBundle *accessBundle = bundle ?: mainBundle;
  NSString *resourcePath = [accessBundle resourcePath] ?: @"";
  NSString *tagFolder = OdrTaggedFolderPathForTag(tag, accessBundle);
  NSString *resourcePathTagDir = [resourcePath stringByAppendingPathComponent:tag ?: @""];
  NSString *modelsDir =
      tagFolder.length > 0 ? [tagFolder stringByAppendingPathComponent:@"models"] : @"";
  BOOL requestBundleNil = request.bundle == nil;
  NSLog(@"[SherpaOnnx ODR] pathNotFound tag=%@ pathForResource=%@ modelsDir=%@ "
        @"accessing=%@ activeRequest=%@ requestBundleNil=%@ accessBundleIsMain=%@",
        tag ?: @"",
        tagFolder ?: @"null",
        modelsDir.length > 0 ? modelsDir : @"null",
        @([self.accessingTags containsObject:tag]),
        @(self.activeRequests[tag] != nil),
        @(requestBundleNil),
        @(accessBundle == mainBundle));
  NSLog(@"[SherpaOnnx ODR] pathNotFound mainBundle=%@ accessBundle=%@",
        [mainBundle bundlePath] ?: @"",
        [accessBundle bundlePath] ?: @"");
  NSLog(@"[SherpaOnnx ODR] pathNotFound resourcePathTagDir=%@ entries=%@",
        resourcePathTagDir,
        OdrListDirectoryEntries(resourcePathTagDir, 16));
  if (tagFolder.length > 0) {
    NSLog(@"[SherpaOnnx ODR] pathNotFound tagFolderEntries=%@",
          OdrListDirectoryEntries(tagFolder, 16));
  }
  NSLog(@"[SherpaOnnx ODR] pathNotFound hint=ship archives under %@/models/ in the ODR-tagged Xcode folder",
        tag ?: @"");
}

#if DEBUG
- (void)logOdrDiagnosticsForTag:(NSString *)tag bundle:(NSBundle *_Nullable)bundle {
  NSDictionary *snapshot = [self odrSnapshotForTag:tag bundle:bundle ?: [NSBundle mainBundle]];
  NSString *path = snapshot[@"resolvedModelsPath"];
  NSString *expected = snapshot[@"expectedModelsPath"];
  NSLog(@"[SherpaOnnx ODR] tag=%@ path=%@ expected=%@ accessing=%@ activeRequest=%@",
        tag,
        path.length > 0 ? path : @"null",
        expected.length > 0 ? expected : @"tag/models/",
        snapshot[@"isAccessingTag"],
        snapshot[@"hasActiveRequest"]);
}
#endif

- (nullable NSString *)assetPackModelsPath:(NSString *)tag {
  dispatch_assert_queue(dispatch_get_main_queue());
  NSBundle *bundle = [self bundleForTag:tag];
  NSString *path = [self odrModelsDirectoryForTag:tag bundle:bundle];
  if (path.length > 0) {
    return path;
  }
  NSLog(@"[SherpaOnnx ODR] getAssetPackPath tag=%@ path=null accessing=%@ activeRequest=%@ "
        @"hint=call ensureAssetPackReady first; ship layout is %@/models/ (bundle pathForResource)",
        tag ?: @"",
        @([self hasOdrAccessForTag:tag]),
        @(self.activeRequests[tag] != nil),
        tag ?: @"");
  return nil;
}

- (BOOL)isTagReady:(NSString *)tag {
  dispatch_assert_queue(dispatch_get_main_queue());
  if (![self hasOdrAccessForTag:tag]) {
    return NO;
  }
  return [self odrModelsDirectoryForTag:tag bundle:[self bundleForTag:tag]] != nil;
}

- (BOOL)hasActiveAccessForTag:(NSString *)tag {
  return [self.accessingTags containsObject:tag] || self.activeRequests[tag] != nil;
}

- (NSBundleResourceRequest *)requestForTag:(NSString *)tag create:(BOOL)create {
  NSBundleResourceRequest *existing = self.activeRequests[tag];
  if (existing || !create) {
    return existing;
  }
  NSBundleResourceRequest *request =
      [[NSBundleResourceRequest alloc] initWithTags:[self tagSetForName:tag]];
  request.loadingPriority = NSBundleResourceRequestLoadingPriorityUrgent;
  self.activeRequests[tag] = request;
  return request;
}

- (void)emitProgressForTag:(NSString *)tag {
  SherpaOnnxOdrProgressHandler handler = self.watchdogs[tag].progressHandler;
  if (handler) {
    handler([self stateDictionaryForTag:tag]);
  }
}

- (void)startObservingProgressForTag:(NSString *)tag request:(NSBundleResourceRequest *)request {
  SherpaOnnxOdrWatchdog *watchdog = self.watchdogs[tag];
  watchdog.fraction = request.progress.fractionCompleted;
  watchdog.completedUnits = request.progress.completedUnitCount;
  [request.progress addObserver:self
                     forKeyPath:@"fractionCompleted"
                        options:NSKeyValueObservingOptionNew
                        context:kOdrProgressKvoContext];
  [request.progress addObserver:self
                     forKeyPath:@"completedUnitCount"
                        options:NSKeyValueObservingOptionNew
                        context:kOdrProgressKvoContext];
}

- (void)stopObservingProgressForTag:(NSString *)tag {
  if (!self.watchdogs[tag]) {
    return;
  }
  NSBundleResourceRequest *request = self.activeRequests[tag];
  if (request) {
    @try {
      [request.progress removeObserver:self forKeyPath:@"fractionCompleted"];
      [request.progress removeObserver:self forKeyPath:@"completedUnitCount"];
    } @catch (__unused NSException *e) {
    }
  }
  [self.watchdogs removeObjectForKey:tag];
}

- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context {
  if (context != kOdrProgressKvoContext) {
    [super observeValueForKeyPath:keyPath ofObject:object change:change context:context];
    return;
  }
  // KVO can run on any thread. Resolve the object on main so a queued
  // notification from a removed or superseded request is harmless.
  dispatch_async(dispatch_get_main_queue(), ^{
    for (NSString *tag in self.watchdogs) {
      NSProgress *progress = self.activeRequests[tag].progress;
      if (progress != object) continue;
      SherpaOnnxOdrWatchdog *watchdog = self.watchdogs[tag];
      double fraction = progress.fractionCompleted;
      int64_t units = progress.completedUnitCount;
      if (units > watchdog.completedUnits || fraction > watchdog.fraction) {
        watchdog.completedUnits = MAX(units, watchdog.completedUnits);
        watchdog.fraction = MAX(fraction, watchdog.fraction);
        watchdog.lastProgressNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      }
      [self emitProgressForTag:tag];
      break;
    }
  });
}

// The watchdog instance is the generation token. Keep only one delayed
// check outstanding per request, even during a burst of progress events.
// CLOCK_UPTIME_RAW excludes sleep, matching dispatch_time's delay.
- (void)scheduleStallCheckForTag:(NSString *)tag afterNs:(int64_t)delay {
  __weak SherpaOnnxOdrWatchdog *token = self.watchdogs[tag];
  dispatch_after(dispatch_time(DISPATCH_TIME_NOW, delay), dispatch_get_main_queue(), ^{
    SherpaOnnxOdrWatchdog *watchdog = token;
    if (!watchdog || self.watchdogs[tag] != watchdog) return;
    uint64_t elapsed = clock_gettime_nsec_np(CLOCK_UPTIME_RAW) - watchdog.lastProgressNs;
    uint64_t timeout = (uint64_t)(watchdog.timeout * NSEC_PER_SEC);
    if (elapsed < timeout) {
      [self scheduleStallCheckForTag:tag afterNs:(int64_t)(timeout - elapsed)];
    } else {
      [self stallTimeoutFiredForTag:tag];
    }
  });
}

- (void)stallTimeoutFiredForTag:(NSString *)tag {
  NSTimeInterval timeoutSec = self.watchdogs[tag].timeout;
  NSLog(@"[SherpaOnnx ODR] branch=stall_timeout tag=%@ timeoutSec=%g",
        tag,
        timeoutSec);
  [self clearAccessForTag:tag];
  [self rejectEnsureWaitersForTag:tag
                             code:@"ODR_STALLED"
                          message:[NSString stringWithFormat:
                                       @"ODR tag \"%@\" stalled (no progress for %gs)",
                                       tag,
                                       timeoutSec]
                            error:nil];
}

- (void)resolveEnsureWaitersForTag:(NSString *)tag {
  NSArray<SherpaOnnxOdrEnsureWaiter *> *waiters = [self.ensureWaiters[tag] copy];
  [self.ensureWaiters removeObjectForKey:tag];
  NSDictionary *state = [self stateDictionaryForTag:tag];
  for (SherpaOnnxOdrEnsureWaiter *waiter in waiters) {
    waiter.resolve(state);
  }
}

- (void)rejectEnsureWaitersForTag:(NSString *)tag
                             code:(NSString *)code
                          message:(NSString *)message
                            error:(NSError *_Nullable)error {
  NSArray<SherpaOnnxOdrEnsureWaiter *> *waiters = [self.ensureWaiters[tag] copy];
  [self.ensureWaiters removeObjectForKey:tag];
  NSLog(@"[SherpaOnnx ODR] branch=reject code=%@ tag=%@ msg=%@",
        code ?: @"",
        tag ?: @"",
        message ?: @"");
  for (SherpaOnnxOdrEnsureWaiter *waiter in waiters) {
    waiter.reject(code, message, error);
  }
}

- (void)beginAccessForTag:(NSString *)tag request:(NSBundleResourceRequest *)request {
  [self.lastErrors removeObjectForKey:tag];
  __weak NSBundleResourceRequest *weakRequest = request;
  [request beginAccessingResourcesWithCompletionHandler:^(NSError *_Nullable error) {
    NSBundleResourceRequest *completed = weakRequest;
    dispatch_async(dispatch_get_main_queue(), ^{
      if (!completed || self.activeRequests[tag] != completed) {
        // Removal or timeout won, possibly followed by a retry of the same tag.
        if (!error) [completed endAccessingResources];
        return;
      }
      [self finishAccessForTag:tag request:completed error:error];
    });
  }];
}

- (void)finishAccessForTag:(NSString *)tag
                   request:(NSBundleResourceRequest *)request
                     error:(NSError *_Nullable)error {
  if (error) {
    NSLog(@"[SherpaOnnx ODR] ensureReady tag=%@ accessFailed domain=%@ code=%ld %@",
          tag ?: @"",
          error.domain ?: @"",
          (long)error.code,
          error.localizedDescription ?: @"");
    [self stopObservingProgressForTag:tag];
    [self.activeRequests removeObjectForKey:tag];
    self.lastErrors[tag] = error;
    [self rejectEnsureWaitersForTag:tag
                                code:@"ODR_FETCH_FAILED"
                             message:error.localizedDescription ?: @"ODR fetch failed"
                               error:error];
    return;
  }

  [self.accessingTags addObject:tag];
  NSBundle *accessBundle = request.bundle ?: [NSBundle mainBundle];
  NSString *modelsPath = [self resolveModelsDirectoryForTag:tag bundle:accessBundle];
  if (modelsPath.length == 0) {
    [self logPathResolutionFailureForTag:tag bundle:accessBundle request:request];
    [self clearAccessForTag:tag];
    [self rejectEnsureWaitersForTag:tag
                                code:@"ODR_PATH_NOT_FOUND"
                             message:OdrModelsPathNotFoundMessage(tag)
                               error:nil];
    return;
  }

  NSLog(@"[SherpaOnnx ODR] ensureReady tag=%@ path=%@ bundle=%@",
        tag ?: @"",
        modelsPath,
        [accessBundle bundlePath] ?: @"");
#if DEBUG
  [self logOdrDiagnosticsForTag:tag bundle:accessBundle];
#endif
  [self emitProgressForTag:tag];
  [self stopObservingProgressForTag:tag];
  [self resolveEnsureWaitersForTag:tag];
}

- (void)enqueueEnsureWaiter:(NSString *)tag
                    resolve:(void (^)(id))resolve
                     reject:(void (^)(NSString *, NSString *, NSError *_Nullable))reject {
  SherpaOnnxOdrEnsureWaiter *waiter = [[SherpaOnnxOdrEnsureWaiter alloc] init];
  waiter.resolve = resolve;
  waiter.reject = reject;
  NSMutableArray<SherpaOnnxOdrEnsureWaiter *> *list = self.ensureWaiters[tag];
  if (!list) {
    list = [NSMutableArray array];
    self.ensureWaiters[tag] = list;
  }
  [list addObject:waiter];
}

- (void)ensureAssetPackReady:(NSString *)tag
             stallTimeoutMs:(double)stallTimeoutMs
           progressHandler:(SherpaOnnxOdrProgressHandler)progressHandler
                   resolve:(void (^)(id))resolve
                    reject:(void (^)(NSString *code, NSString *message, NSError *_Nullable error))reject {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (tag.length == 0) {
      reject(@"ODR_INVALID_TAG", @"ODR tag is empty", nil);
      return;
    }

    if ([self.accessingTags containsObject:tag] && ![self isTagReady:tag]) {
      [self clearAccessForTag:tag];
    }

    if ([self isTagReady:tag]) {
      NSDictionary *state = [self stateDictionaryForTag:tag];
      if (progressHandler) {
        progressHandler(state);
      }
      resolve(state);
      return;
    }

    [self enqueueEnsureWaiter:tag resolve:resolve reject:reject];

    BOOL needsRequest = self.activeRequests[tag] == nil;
    NSBundleResourceRequest *request = [self requestForTag:tag create:YES];
    // An ensure can join a plain fetch, which has no observer or timer yet.
    // Additional waiters must not reset the no-progress interval.
    if (!self.watchdogs[tag]) {
      SherpaOnnxOdrWatchdog *watchdog = [SherpaOnnxOdrWatchdog new];
      watchdog.timeout = stallTimeoutMs > 0 && stallTimeoutMs < INT64_MAX / NSEC_PER_MSEC
          ? stallTimeoutMs / 1000.0 : kOdrDefaultStallTimeoutSeconds;
      self.watchdogs[tag] = watchdog;
      [self startObservingProgressForTag:tag request:request];
      watchdog.lastProgressNs = clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
      [self scheduleStallCheckForTag:tag afterNs:(int64_t)(watchdog.timeout * NSEC_PER_SEC)];
    }
    if (progressHandler) self.watchdogs[tag].progressHandler = progressHandler;
    if (needsRequest) [self beginAccessForTag:tag request:request];
    [self emitProgressForTag:tag];
  });
}

- (void)fetchAssetPack:(NSString *)tag
               resolve:(void (^)(id result))resolve
                reject:(void (^)(NSString *code, NSString *message, NSError *_Nullable error))reject {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (tag.length == 0) {
      reject(@"ODR_INVALID_TAG", @"ODR tag is empty", nil);
      return;
    }

    if ([self.accessingTags containsObject:tag] && ![self isTagReady:tag]) {
      [self clearAccessForTag:tag];
    }

    if (self.activeRequests[tag] != nil) {
      resolve(@YES);
      return;
    }

    [self enqueueEnsureWaiter:tag resolve:^(__unused id state) {
      resolve(@YES);
    } reject:reject];
    [self beginAccessForTag:tag request:[self requestForTag:tag create:YES]];
  });
}

- (NSDictionary *)stateDictionaryForTag:(NSString *)tag {
  NSMutableDictionary *map = [NSMutableDictionary dictionary];
  map[@"packName"] = tag;
  map[@"errorCode"] = @0;

  NSError *lastError = self.lastErrors[tag];
  if (lastError) {
    map[@"status"] = @"failed";
    map[@"bytesDownloaded"] = @0;
    map[@"totalBytes"] = @0;
    map[@"errorCode"] = @(lastError.code);
    return map;
  }

  if ([self isTagReady:tag]) {
    map[@"status"] = @"completed";
    map[@"bytesDownloaded"] = @100;
    map[@"totalBytes"] = @100;
    return map;
  }

  NSBundleResourceRequest *request = self.activeRequests[tag];
  if (request) {
    NSProgress *progress = request.progress;
    map[@"status"] = @"downloading";
    int64_t total = progress.totalUnitCount > 0 ? progress.totalUnitCount : 0;
    map[@"bytesDownloaded"] = @(progress.completedUnitCount);
    map[@"totalBytes"] = @(total);
    return map;
  }

  if ([self hasActiveAccessForTag:tag]) {
    map[@"status"] = @"downloading";
  } else {
    map[@"status"] = @"not_installed";
  }
  map[@"bytesDownloaded"] = @0;
  map[@"totalBytes"] = @0;
  return map;
}

- (void)getAssetPackState:(NSString *)tag
                  resolve:(void (^)(id result))resolve
                   reject:(void (^)(NSString *code, NSString *message, NSError *_Nullable error))reject {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (tag.length == 0) {
      reject(@"ODR_INVALID_TAG", @"ODR tag is empty", nil);
      return;
    }
    resolve([self stateDictionaryForTag:tag]);
  });
}

- (void)removeAssetPack:(NSString *)tag
                resolve:(void (^)(id result))resolve
                 reject:(void (^)(NSString *code, NSString *message, NSError *_Nullable error))reject {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (tag.length == 0) {
      reject(@"ODR_INVALID_TAG", @"ODR tag is empty", nil);
      return;
    }
    [self clearAccessForTag:tag];
    [self.lastErrors removeObjectForKey:tag];
    if (self.ensureWaiters[tag].count > 0) {
      NSLog(@"[SherpaOnnx ODR] branch=remove_rejects_waiters tag=%@", tag);
      [self rejectEnsureWaitersForTag:tag
                                 code:@"ODR_REMOVED"
                              message:[NSString stringWithFormat:
                                           @"ODR tag \"%@\" access ended while ensure was pending",
                                           tag]
                                error:nil];
    }
    resolve(@0);
  });
}

- (void)listOdrDeliverySnapshot:(NSString *)tag
                        resolve:(void (^)(id result))resolve
                         reject:(void (^)(NSString *code, NSString *message, NSError *_Nullable error))reject {
  dispatch_async(dispatch_get_main_queue(), ^{
    if (tag.length == 0) {
      reject(@"ODR_INVALID_TAG", @"ODR tag is empty", nil);
      return;
    }
    resolve([self odrSnapshotForTag:tag bundle:[self bundleForTag:tag]]);
  });
}

@end
