/**
 * SherpaOnnx+FileIO.mm
 *
 * File I/O bridge methods: copyFile, saveText, shareFiles, cancelFileIO.
 */

#import "SherpaOnnx.h"
#import "FileIOResolver.h"
#import "FileIOStreamCopy.h"
#include <memory>
#include <sys/stat.h>
#include "SoCancel.h"
#include "SoObjC.h"
#import <React/RCTLog.h>
#import <React/RCTUtils.h>
#import <UIKit/UIKit.h>

static void FIOCleanupHandles(NSArray<FileIOReadHandle *> *handles)
{
  for (FileIOReadHandle *h in handles) {
    [h cleanup];
  }
}

/**
 * One open share sheet. The completion handler also runs when a target is cancelled
 * while the sheet stays open, so the promise settles only once the sheet is gone; the
 * files stay readable until then.
 */
@interface FIOShareSession : NSObject
@property (nonatomic, strong) NSArray<FileIOReadHandle *> *handles;
@property (nonatomic, copy) RCTPromiseResolveBlock resolve;
@property (nonatomic, weak) UIActivityViewController *sheet;
@property (nonatomic, copy, nullable) NSString *activityType;
@property (nonatomic, assign) BOOL completed;
@property (nonatomic, assign) BOOL settled;
- (void)settleWhenClosed;
@end

@implementation FIOShareSession
- (void)settleWhenClosed
{
  if (self.settled) return;
  UIActivityViewController *sheet = self.sheet;
  if (!self.completed && sheet != nil && sheet.view.window != nil) {
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, (int64_t)(0.3 * NSEC_PER_SEC)),
                   dispatch_get_main_queue(), ^{
                     [self settleWhenClosed];
                   });
    return;
  }
  self.settled = YES;
  FIOCleanupHandles(self.handles);
  self.resolve(@{
    @"completed": @(self.completed),
    @"activityType": self.activityType ?: (id)[NSNull null],
  });
}
@end

@implementation SherpaOnnx (FileIO)

- (void)copyFile:(NSDictionary *)source
     destination:(NSDictionary *)destination
       overwrite:(BOOL)overwrite
createParentDirectories:(BOOL)createParentDirectories
     operationId:(NSString *)operationId
         resolve:(RCTPromiseResolveBlock)resolve
          reject:(RCTPromiseRejectBlock)reject
{
  // Registered here, before the work is queued; the block owns the registration (common/SoCancel.h).
  std::shared_ptr<sherpaonnx::cancel::ScopedCancel> cancelScope;
  @try {
    cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
        Utf8FromNSString(operationId), sherpaonnx::cancel::Early::kIgnore);
  } @catch (NSException *exception) {
    reject(kFIOErrResolveError, exception.reason, nil);
    return;
  } @catch (...) {
    reject(kFIOErrResolveError, @"Cannot register file copy", nil);
    return;
  }

  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    NSString *errCode = nil, *errMsg = nil;

    FileIOReadHandle *rh = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
    if (!rh) {
      reject(errCode, errMsg, nil);
      return;
    }

    FileIOWriteHandle *wh = [FileIOResolver resolveDestination:destination overwrite:overwrite
                                       createParentDirectories:createParentDirectories
                                                         error:&errCode message:&errMsg];
    if (!wh) {
      [rh cleanup];
      reject(errCode, errMsg, nil);
      return;
    }

    SherpaOnnx * __weak weakSelf = self;
    void (^progressBlock)(int64_t, int64_t, int) = ^(int64_t bytesTransferred, int64_t totalBytes, int percent) {
      [weakSelf emitFileIOProgress:operationId bytesTransferred:bytesTransferred totalBytes:totalBytes percent:percent];
    };

    int64_t bytesCopied = -1;
    @try {
      struct stat input, output;
      if (cancelScope->IsCancelled()) {
        errCode = kFIOErrCancelled;
        errMsg = @"Operation cancelled";
      } else if (rh.isFilePath && wh.isFilePath &&
                 stat(rh.filePath.fileSystemRepresentation, &input) == 0 &&
                 stat(wh.filePath.fileSystemRepresentation, &output) == 0 &&
                 input.st_dev == output.st_dev && input.st_ino == output.st_ino) {
        errCode = kFIOErrInvalidArgument;
        errMsg = @"Source and destination are the same file";
      } else if ([wh prepareForOverwriteWithError:&errCode message:&errMsg]) {
        // Both copy paths clean up failed writes before security-scoped access ends.
        if (rh.isFilePath) {
          bytesCopied = [FileIOStreamCopy copyFromPath:rh.filePath toPath:wh.filePath
                                           operationId:operationId onProgress:progressBlock
                                                 error:&errCode message:&errMsg];
        } else {
          bytesCopied = [FileIOStreamCopy copyFromStream:rh.stream totalBytes:MAX(rh.length, 0)
                                                  toPath:wh.filePath operationId:operationId
                                              onProgress:progressBlock error:&errCode message:&errMsg];
        }
      }
    } @catch (NSException *exception) {
      errCode = kFIOErrWriteError;
      errMsg = exception.reason;
    } @catch (...) {
      errCode = kFIOErrWriteError;
      errMsg = @"Copy failed";
    } @finally {
      [rh cleanup];
      [wh cleanup];
    }

    if (bytesCopied < 0) {
      reject(errCode ?: kFIOErrReadError, errMsg ?: @"Copy failed", nil);
      return;
    }

    resolve(@{
      @"bytesCopied": @((double)bytesCopied),
      @"outputKind": @"fs",
      @"outputPath": wh.resultPath,
    });
  });
}

- (void)readText:(NSDictionary *)source
       encoding:(NSString *)encoding
        resolve:(RCTPromiseResolveBlock)resolve
         reject:(RCTPromiseRejectBlock)reject
{
  dispatch_async(dispatch_get_global_queue(DISPATCH_QUEUE_PRIORITY_DEFAULT, 0), ^{
    NSString *enc = [encoding lowercaseString];
    if (![enc isEqualToString:@"utf8"] && ![enc isEqualToString:@"utf-8"]) {
      reject(kFIOErrInvalidArgument,
             [NSString stringWithFormat:@"Unsupported text encoding: %@", encoding], nil);
      return;
    }

    NSString *errCode = nil, *errMsg = nil;
    FileIOReadHandle *rh = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
    if (!rh) {
      reject(errCode ?: kFIOErrResolveError, errMsg ?: @"Cannot resolve source", nil);
      return;
    }

    NSData *data = nil;
    NSError *readErr = nil;
    if (rh.isFilePath) {
      data = [NSData dataWithContentsOfFile:rh.filePath
                                    options:NSDataReadingMappedIfSafe
                                      error:&readErr];
    } else if (rh.stream) {
      NSMutableData *buf = [NSMutableData data];
      uint8_t chunk[64 * 1024];
      [rh.stream open];
      NSInteger n;
      while ((n = [rh.stream read:chunk maxLength:sizeof(chunk)]) > 0) {
        [buf appendBytes:chunk length:(NSUInteger)n];
      }
      readErr = n < 0 ? rh.stream.streamError : nil;
      [rh.stream close];
      data = n < 0 ? nil : buf;
    }
    [rh cleanup];

    if (!data) {
      reject(kFIOErrReadError, readErr ? readErr.localizedDescription : @"Read failed", readErr);
      return;
    }

    // Strict UTF-8: invalid bytes make initWithData return nil instead of silently mangling.
    NSString *text = [[NSString alloc] initWithData:data encoding:NSUTF8StringEncoding];
    if (!text) {
      reject(kFIOErrReadError, @"File is not valid UTF-8 text", nil);
      return;
    }
    if (text.length > 0 && [text characterAtIndex:0] == 0xFEFF) {
      text = [text substringFromIndex:1];
    }
    resolve(text);
  });
}

- (void)saveText:(NSString *)text
     destination:(NSDictionary *)destination
        encoding:(NSString *)encoding
       overwrite:(BOOL)overwrite
         resolve:(RCTPromiseResolveBlock)resolve
          reject:(RCTPromiseRejectBlock)reject
{
  NSString *errCode = nil, *errMsg = nil;
  FileIOWriteHandle *wh = [FileIOResolver resolveDestination:destination overwrite:overwrite
                                     createParentDirectories:YES error:&errCode message:&errMsg];
  if (!wh) {
    reject(errCode, errMsg, nil);
    return;
  }

  @try {
    NSData *data = [text dataUsingEncoding:NSUTF8StringEncoding];
    if (wh.isFilePath) {
      NSError *writeErr = nil;
      if (![data writeToFile:wh.filePath options:NSDataWritingAtomic error:&writeErr]) {
        [wh cleanup];
        reject(kFIOErrWriteError, writeErr ? writeErr.localizedDescription : @"Write failed", writeErr);
        return;
      }
    }
    [wh cleanup];
    resolve(@{
      @"outputKind": @"fs",
      @"outputPath": wh.resultPath,
    });
  } @catch (NSException *e) {
    [wh cleanup];
    reject(kFIOErrWriteError, e.reason, nil);
  }
}

- (void)shareFiles:(NSArray *)sources
           options:(NSDictionary *)options
           resolve:(RCTPromiseResolveBlock)resolve
            reject:(RCTPromiseRejectBlock)reject
{
  if (![sources isKindOfClass:[NSArray class]] || sources.count == 0) {
    reject(kFIOErrInvalidArgument, @"shareFiles needs at least one source", nil);
    return;
  }

  NSMutableArray<FileIOReadHandle *> *handles = [NSMutableArray arrayWithCapacity:sources.count];
  NSMutableArray<NSURL *> *urls = [NSMutableArray arrayWithCapacity:sources.count];
  for (id source in sources) {
    if (![source isKindOfClass:[NSDictionary class]]) {
      FIOCleanupHandles(handles);
      reject(kFIOErrInvalidArgument, @"Each source must be an object", nil);
      return;
    }
    NSString *errCode = nil, *errMsg = nil;
    FileIOReadHandle *rh = [FileIOResolver resolveSource:source error:&errCode message:&errMsg];
    if (!rh) {
      FIOCleanupHandles(handles);
      reject(errCode, errMsg, nil);
      return;
    }
    [handles addObject:rh];
    if (!rh.isFilePath) {
      FIOCleanupHandles(handles);
      reject(kFIOErrInvalidArgument, @"Cannot share stream sources directly", nil);
      return;
    }
    [urls addObject:[NSURL fileURLWithPath:rh.filePath]];
  }

  NSDictionary *anchor = nil;
  if ([options isKindOfClass:[NSDictionary class]] &&
      [options[@"anchor"] isKindOfClass:[NSDictionary class]]) {
    anchor = options[@"anchor"];
  }

  dispatch_async(dispatch_get_main_queue(), ^{
    UIViewController *controller = RCTPresentedViewController();
    if (!controller) {
      FIOCleanupHandles(handles);
      reject(kFIOErrResolveError, @"No active view controller", nil);
      return;
    }

    UIActivityViewController *activity =
        [[UIActivityViewController alloc] initWithActivityItems:urls applicationActivities:nil];

    // On iPad the sheet is a popover; without a source it raises an exception.
    UIPopoverPresentationController *popover = activity.popoverPresentationController;
    if (popover) {
      UIView *view = controller.view;
      popover.sourceView = view;
      if (anchor) {
        CGRect inWindow = CGRectMake([anchor[@"x"] doubleValue], [anchor[@"y"] doubleValue],
                                     [anchor[@"width"] doubleValue], [anchor[@"height"] doubleValue]);
        popover.sourceRect = [view convertRect:inWindow fromView:nil];
      } else {
        popover.sourceRect = CGRectMake(CGRectGetMidX(view.bounds), CGRectGetMidY(view.bounds), 0, 0);
        popover.permittedArrowDirections = 0;
      }
    }

    FIOShareSession *session = [FIOShareSession new];
    session.handles = handles;
    session.resolve = resolve;
    session.sheet = activity;
    activity.completionWithItemsHandler =
        ^(UIActivityType activityType, BOOL completed, NSArray *returnedItems, NSError *error) {
          dispatch_async(dispatch_get_main_queue(), ^{
            session.activityType = activityType;
            session.completed = completed;
            [session settleWhenClosed];
          });
        };

    [controller presentViewController:activity animated:YES completion:nil];
  });
}

- (void)cancelFileIO:(NSString *)operationId
             resolve:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject
{
  @try {
    sherpaonnx::cancel::Cancel(Utf8FromNSString(operationId));
  } @catch (NSException *exception) {
    reject(kFIOErrResolveError, exception.reason, nil);
    return;
  } @catch (...) {
    reject(kFIOErrResolveError, @"Cannot cancel file operation", nil);
    return;
  }
  resolve(nil);
}

- (void)configureFileIO:(NSDictionary *)options
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
  NSDictionary *cache = nil;
  if ([options isKindOfClass:[NSDictionary class]]) {
    id raw = options[@"noFdCache"];
    if ([raw isKindOfClass:[NSDictionary class]]) {
      cache = (NSDictionary *)raw;
    } else if (raw != nil && raw != [NSNull null]) {
      reject(kFIOErrInvalidArgument, @"noFdCache must be an object", nil);
      return;
    }
  }
  NSString *errCode = nil;
  NSString *errMsg = nil;
  NSNumber *maxBytes = nil;
  NSNumber *maxAgeMs = nil;
  if (cache[@"maxBytes"] != nil && cache[@"maxBytes"] != [NSNull null]) {
    maxBytes = cache[@"maxBytes"];
  }
  if (cache[@"maxAgeMs"] != nil && cache[@"maxAgeMs"] != [NSNull null]) {
    maxAgeMs = cache[@"maxAgeMs"];
  }
  [FileIOResolver configureNoFdCacheMaxBytes:maxBytes
                                    maxAgeMs:maxAgeMs
                                       error:&errCode
                                     message:&errMsg];
  if (errCode) {
    reject(errCode, errMsg, nil);
    return;
  }
  resolve(nil);
}

- (void)emitFileIOProgress:(NSString *)operationId
          bytesTransferred:(int64_t)bytesTransferred
                totalBytes:(int64_t)totalBytes
                   percent:(int)percent
{
  [self sendEventWithName:@"fileIOProgress" body:@{
    @"operationId": operationId,
    @"bytesTransferred": @((double)bytesTransferred),
    @"totalBytes": @((double)totalBytes),
    @"percent": @(percent),
  }];
}

@end
