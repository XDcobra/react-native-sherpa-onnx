#import "VideoExportBackground.h"

#import <BackgroundTasks/BackgroundTasks.h>
#import <UIKit/UIKit.h>

#include <mutex>

#include "encode/ExportGate.h"
#include "VideoLog.h"

namespace {

std::mutex gMu;
/** Running continued-processing tasks with GPU resources (keep the gate open). */
int gGpuTasks = 0;
bool gActive = true;

void Apply() {
  std::lock_guard<std::mutex> lock(gMu);
  sherpa_onnx::video::ExportGate::Instance().SetOpen(gActive || gGpuTasks > 0);
}

}  // namespace

/** Per export: its continued-processing task (iOS 26+), once the system started it. */
@interface SherpaVideoExportTask : NSObject
@property(nonatomic, strong) BGTask *task;
@property(nonatomic, assign) BOOL gpu;
@property(nonatomic, assign) BOOL ended;
@end

@implementation SherpaVideoExportTask
@end

static NSMutableDictionary<NSString *, SherpaVideoExportTask *> *Tasks() {
  static NSMutableDictionary *d = [NSMutableDictionary dictionary];
  return d;
}

static NSMutableSet<NSString *> *Registered() {
  static NSMutableSet *s = [NSMutableSet set];
  return s;
}

void SherpaVideoInstallExportGate(void) {
  static dispatch_once_t once;
  dispatch_once(&once, ^{
    NSNotificationCenter *nc = [NSNotificationCenter defaultCenter];
    [nc addObserverForName:UIApplicationWillResignActiveNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification *) {
                  {
                    std::lock_guard<std::mutex> lock(gMu);
                    gActive = false;
                  }
                  VIDEO_LOGI("video.export app resigns active: GPU export pauses");
                  Apply();
                }];
    [nc addObserverForName:UIApplicationDidBecomeActiveNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification *) {
                  {
                    std::lock_guard<std::mutex> lock(gMu);
                    gActive = true;
                  }
                  VIDEO_LOGI("video.export app active: GPU export resumes");
                  Apply();
                }];
    dispatch_async(dispatch_get_main_queue(), ^{
      {
        std::lock_guard<std::mutex> lock(gMu);
        gActive = UIApplication.sharedApplication.applicationState != UIApplicationStateBackground;
      }
      Apply();
    });
  });
}

void SherpaVideoExportBegin(NSString *operationId, NSDictionary *background) {
  NSString *identifier = [background[@"identifier"] isKindOfClass:[NSString class]]
                             ? background[@"identifier"]
                             : nil;
  if (identifier.length == 0 || operationId.length == 0) return;
  if (@available(iOS 26.0, *)) {
    NSString *title = [background[@"title"] isKindOfClass:[NSString class]] ? background[@"title"]
                                                                             : @"Exporting video";
    NSString *subtitle =
        [background[@"subtitle"] isKindOfClass:[NSString class]] ? background[@"subtitle"] : @"";
    SherpaVideoExportTask *entry = [SherpaVideoExportTask new];
    @synchronized(Tasks()) {
      Tasks()[operationId] = entry;
    }
    BGTaskScheduler *scheduler = BGTaskScheduler.sharedScheduler;
    const BOOL gpu =
        (BGTaskScheduler.supportedResources & BGContinuedProcessingTaskRequestResourcesGPU) != 0;
    @synchronized(Registered()) {
      if (![Registered() containsObject:identifier]) {
        // One launch handler per identifier: it finds the export by the
        // identifier the request carried.
        const BOOL ok = [scheduler
            registerForTaskWithIdentifier:identifier
                               usingQueue:nil
                            launchHandler:^(BGTask *task) {
                              SherpaVideoExportTask *found = nil;
                              @synchronized(Tasks()) {
                                for (SherpaVideoExportTask *t in Tasks().allValues) {
                                  if (t.task == nil && !t.ended) {
                                    found = t;
                                    break;
                                  }
                                }
                              }
                              if (found == nil) {
                                [task setTaskCompletedWithSuccess:YES];
                                return;
                              }
                              found.task = task;
                              found.gpu = gpu;
                              if (gpu) {
                                std::lock_guard<std::mutex> lock(gMu);
                                ++gGpuTasks;
                              }
                              Apply();
                              task.expirationHandler = ^{
                                // The system takes the task back: the export pauses
                                // until the app is active again.
                                if (found.gpu) {
                                  std::lock_guard<std::mutex> lock(gMu);
                                  --gGpuTasks;
                                  found.gpu = NO;
                                }
                                Apply();
                              };
                            }];
        if (ok) [Registered() addObject:identifier];
      }
    }
    BGContinuedProcessingTaskRequest *req =
        [[BGContinuedProcessingTaskRequest alloc] initWithIdentifier:identifier
                                                               title:title
                                                            subtitle:subtitle];
    if (gpu) req.requiredResources = BGContinuedProcessingTaskRequestResourcesGPU;
    NSError *err = nil;
    if (![scheduler submitTaskRequest:req error:&err]) {
      VIDEO_LOGW("video.export continued-processing request refused: %s",
                 err.localizedDescription.UTF8String ?: "?");
    } else {
      VIDEO_LOGI("video.export continued-processing requested gpu=%d", gpu ? 1 : 0);
    }
  }
}

void SherpaVideoExportProgress(NSString *operationId, int percent) {
  if (@available(iOS 26.0, *)) {
    SherpaVideoExportTask *entry = nil;
    @synchronized(Tasks()) {
      entry = Tasks()[operationId];
    }
    BGTask *task = entry.task;
    if ([task isKindOfClass:[BGContinuedProcessingTask class]]) {
      NSProgress *p = ((BGContinuedProcessingTask *)task).progress;
      p.totalUnitCount = 100;
      p.completedUnitCount = percent;
    }
  }
}

void SherpaVideoExportEnd(NSString *operationId, BOOL success) {
  SherpaVideoExportTask *entry = nil;
  @synchronized(Tasks()) {
    entry = Tasks()[operationId];
    [Tasks() removeObjectForKey:operationId ?: @""];
  }
  if (entry == nil) return;
  entry.ended = YES;
  if (entry.gpu) {
    std::lock_guard<std::mutex> lock(gMu);
    --gGpuTasks;
  }
  Apply();
  [entry.task setTaskCompletedWithSuccess:success];
}
