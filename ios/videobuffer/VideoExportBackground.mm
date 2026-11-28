#import "VideoExportBackground.h"

#import <BackgroundTasks/BackgroundTasks.h>
#import <UIKit/UIKit.h>

#include <string>

#include "encode/ExportGate.h"
#include "encode/ExportTaskTracker.h"
#include "VideoLog.h"

namespace {

/**
 * Which export has which continued-processing task, and the gate it implies
 * (ExportTaskTracker: every transition under one lock, host tested). The
 * system's BGTask objects live in `Tasks()`, by the tracker's token.
 */
sherpa_onnx::video::ExportTaskTracker &Tracker() {
  static sherpa_onnx::video::ExportTaskTracker tracker([](bool open) {
    sherpa_onnx::video::ExportGate::Instance().SetOpen(open);
  });
  return tracker;
}

std::string Str(NSString *s) { return std::string(s.UTF8String ?: ""); }

}  // namespace

/** The running continued-processing tasks (iOS 26+) by tracker token; guarded by @synchronized. */
static NSMutableDictionary<NSNumber *, BGTask *> *Tasks() {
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
                  Tracker().SetActive(false);
                  VIDEO_LOGI("video.export app resigns active: GPU export pauses");
                }];
    [nc addObserverForName:UIApplicationDidBecomeActiveNotification
                    object:nil
                     queue:nil
                usingBlock:^(NSNotification *) {
                  Tracker().SetActive(true);
                  VIDEO_LOGI("video.export app active: GPU export resumes");
                }];
    dispatch_async(dispatch_get_main_queue(), ^{
      Tracker().SetActive(UIApplication.sharedApplication.applicationState !=
                          UIApplicationStateBackground);
    });
  });
}

/** Completes a system task; never under a lock. */
static void Complete(BGTask *task, BOOL success) {
  if (task != nil) [task setTaskCompletedWithSuccess:success];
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
    BGTaskScheduler *scheduler = BGTaskScheduler.sharedScheduler;
    const BOOL gpu =
        (BGTaskScheduler.supportedResources & BGContinuedProcessingTaskRequestResourcesGPU) != 0;
    BGTask *replacedTask = nil;
    @synchronized(Tasks()) {
      uint64_t replaced = 0;
      Tracker().Begin(Str(operationId), Str(identifier), gpu, &replaced);
      if (replaced != 0) {
        NSNumber *key = @(replaced);
        replacedTask = Tasks()[key];
        [Tasks() removeObjectForKey:key];
      }
    }
    Complete(replacedTask, NO);
    @synchronized(Registered()) {
      if (![Registered() containsObject:identifier]) {
        // One launch handler per identifier: the task it gets names the
        // export that asked for it.
        const BOOL ok = [scheduler
            registerForTaskWithIdentifier:identifier
                               usingQueue:nil
                            launchHandler:^(BGTask *task) {
                              uint64_t token = 0;
                              @synchronized(Tasks()) {
                                token = Tracker().Launch(Str(task.identifier));
                                if (token != 0) Tasks()[@(token)] = task;
                              }
                              if (token == 0) {
                                // Its export ended (or never asked for it).
                                Complete(task, YES);
                                return;
                              }
                              __weak BGTask *weakTask = task;
                              task.expirationHandler = ^{
                                // The system takes the task back: it is completed
                                // now, and the export pauses until the app is active
                                // again.
                                BGTask *strongTask = weakTask;  // before it leaves `Tasks()`
                                BOOL complete = NO;
                                @synchronized(Tasks()) {
                                  complete = Tracker().Expire(token);
                                  [Tasks() removeObjectForKey:@(token)];
                                }
                                if (complete) Complete(strongTask, NO);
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
    BGTask *task = nil;
    @synchronized(Tasks()) {
      const uint64_t token = Tracker().RunningTask(Str(operationId));
      if (token != 0) task = Tasks()[@(token)];
    }
    if ([task isKindOfClass:[BGContinuedProcessingTask class]]) {
      NSProgress *p = ((BGContinuedProcessingTask *)task).progress;
      p.totalUnitCount = 100;
      p.completedUnitCount = percent;
    }
  }
}

void SherpaVideoExportEnd(NSString *operationId, BOOL success) {
  if (operationId.length == 0) return;
  BGTask *task = nil;
  @synchronized(Tasks()) {
    const uint64_t token = Tracker().End(Str(operationId));
    if (token != 0) {
      NSNumber *key = @(token);
      task = Tasks()[key];
      [Tasks() removeObjectForKey:key];
    }
  }
  Complete(task, success);
}
