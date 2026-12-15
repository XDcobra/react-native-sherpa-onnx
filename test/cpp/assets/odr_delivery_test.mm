#include <gtest/gtest.h>
#import <Foundation/Foundation.h>

// macOS has no ODR service. Keep the real NSProgress, KVO, dispatch queues
// and delivery implementation, controlling only when the request finishes.
@interface TestResourceRequest : NSObject
@property(nonatomic) double loadingPriority;
@property(nonatomic, strong) NSProgress *progress;
@property(nonatomic, strong) NSBundle *bundle;
@property(nonatomic, copy) void (^completion)(NSError *);
@property(nonatomic) BOOL ended;
@end

@implementation TestResourceRequest
- (instancetype)initWithTags:(NSSet *)tags {
  if ((self = [super init])) {
    _progress = [NSProgress discreteProgressWithTotalUnitCount:1000000];
  }
  return self;
}

- (void)beginAccessingResourcesWithCompletionHandler:(void (^)(NSError *))handler {
  EXPECT_TRUE(NSThread.isMainThread);
  self.completion = handler;
}

- (void)endAccessingResources {
  self.ended = YES;
}
@end

#define NSBundleResourceRequest TestResourceRequest
#define NSBundleResourceRequestLoadingPriorityUrgent 1
// Clang treats an imported implementation as a public header for this diagnostic.
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wnullability-completeness"
#import "OdrDelivery.mm"
#pragma clang diagnostic pop
#undef NSBundleResourceRequestLoadingPriorityUrgent
#undef NSBundleResourceRequest

namespace {
// Pump the main queue until the observed condition holds. Only the silent
// request test needs to wait for a real timeout.
bool WaitUntil(BOOL (^ready)(void)) {
  NSDate *limit = [NSDate dateWithTimeIntervalSinceNow:3];
  while (!ready() && limit.timeIntervalSinceNow > 0) {
    [NSRunLoop.mainRunLoop runUntilDate:[NSDate dateWithTimeIntervalSinceNow:0.005]];
  }
  return ready();
}

void (^const UnexpectedSuccess)(id) = ^(id) {
  ADD_FAILURE() << "Unexpected resource access";
};

TEST(OdrDelivery, SilentRequestFromWorkerStallsWithAllWaiters) {
  @autoreleasepool {
    SherpaOnnxOdrDelivery *delivery = [SherpaOnnxOdrDelivery new];
    __block int stalled = 0;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      for (int i = 0; i < 2; ++i) {
        [delivery ensureAssetPackReady:@"silent" stallTimeoutMs:i == 0 ? 100 : 10000
            progressHandler:nil resolve:UnexpectedSuccess
            reject:^(NSString *code, NSString *, NSError *) {
              EXPECT_TRUE(NSThread.isMainThread);
              EXPECT_TRUE([code isEqualToString:@"ODR_STALLED"]);
              ++stalled;
            }];
      }
    });
    ASSERT_TRUE(WaitUntil(^BOOL { return stalled == 2; }));
    EXPECT_EQ(delivery.activeRequests.count, 0u);
    EXPECT_EQ(delivery.watchdogs.count, 0u);
    EXPECT_EQ(delivery.ensureWaiters.count, 0u);
  }
}

TEST(OdrDelivery, WorkerProgressMovesDeadlineAndJoinedFetchSettlesBoth) {
  @autoreleasepool {
    SherpaOnnxOdrDelivery *delivery = [SherpaOnnxOdrDelivery new];
    __block int failed = 0;
    auto reject = ^(NSString *code, NSString *, NSError *) {
      EXPECT_TRUE([code isEqualToString:@"ODR_FETCH_FAILED"]);
      ++failed;
    };
    [delivery fetchAssetPack:@"joined" resolve:UnexpectedSuccess reject:reject];
    [delivery ensureAssetPackReady:@"joined" stallTimeoutMs:10000 progressHandler:nil
                          resolve:UnexpectedSuccess reject:reject];
    ASSERT_TRUE(WaitUntil(^BOOL { return delivery.watchdogs[@"joined"] != nil; }));
    TestResourceRequest *request = delivery.activeRequests[@"joined"];
    SherpaOnnxOdrWatchdog *watchdog = delivery.watchdogs[@"joined"];
    uint64_t initial = watchdog.lastProgressNs;
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), ^{
      request.progress.completedUnitCount = 1;
    });
    ASSERT_TRUE(WaitUntil(^BOOL { return watchdog.completedUnits == 1; }));
    EXPECT_GT(watchdog.lastProgressNs, initial);
    request.completion([NSError errorWithDomain:@"fixture" code:-1 userInfo:nil]);
    ASSERT_TRUE(WaitUntil(^BOOL { return failed == 2; }));
    EXPECT_EQ(delivery.watchdogs.count, 0u);
    EXPECT_EQ(delivery.activeRequests.count, 0u);
  }
}

TEST(OdrDelivery, RemovalAndRetryIgnoreQueuedKvoAndLateCompletion) {
  @autoreleasepool {
    SherpaOnnxOdrDelivery *delivery = [SherpaOnnxOdrDelivery new];
    __block int removed = 0;
    auto ensure = ^{
      [delivery ensureAssetPackReady:@"retry" stallTimeoutMs:10000 progressHandler:nil
          resolve:UnexpectedSuccess
          reject:^(NSString *code, NSString *, NSError *) {
            EXPECT_TRUE([code isEqualToString:@"ODR_REMOVED"]);
            ++removed;
          }];
    };
    auto remove = ^{
      [delivery removeAssetPack:@"retry" resolve:^(id) {}
          reject:^(NSString *, NSString *, NSError *) { ADD_FAILURE() << "Removal failed"; }];
    };
    ensure();
    ASSERT_TRUE(WaitUntil(^BOOL { return delivery.activeRequests[@"retry"] != nil; }));
    TestResourceRequest *old = delivery.activeRequests[@"retry"];
    remove();
    ensure();
    // Queue a notification while still observed, behind the remove and retry blocks.
    old.progress.completedUnitCount = 99;
    old.completion(nil);
    ASSERT_TRUE(WaitUntil(^BOOL { return old.ended; }));
    EXPECT_EQ(removed, 1);
    EXPECT_TRUE(old.progress.cancelled);
    EXPECT_TRUE(delivery.activeRequests[@"retry"] != old);
    ASSERT_TRUE(delivery.watchdogs[@"retry"]);
    EXPECT_EQ(delivery.watchdogs[@"retry"].completedUnits, 0);
    remove();
    EXPECT_TRUE(WaitUntil(^BOOL { return removed == 2; }));
  }
}
}  // namespace
