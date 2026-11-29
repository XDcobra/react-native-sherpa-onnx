/**
 * SherpaOnnx.mm
 *
 * Purpose: Main React Native TurboModule for SherpaOnnx. Implements resolveBundledAssetPath (delegates to
 * ios/assets/bridge), extractArchive/computeFileSha256 via sherpa-onnx-archive-helper, capability
 * probes (Core ML session probe; QNN/NNAPI are Android-only), and event registration. Asset/path logic lives in
 * ios/assets/{bridge,core}; pipeline audio in ios/audio/{bridge,pipeline}; STT in ios/stt/bridge
 * (SherpaOnnx+STT.mm, SherpaOnnx+OnlineSTT.mm); TTS in ios/tts/bridge (SherpaOnnx+TTS*.mm) plus
 * ios/tts/{engine,native,options,subtitle,wav}; file I/O in fileio/ (SherpaOnnx+FileIO.mm).
 */

#import "SherpaOnnx.h"
#import "assets/bridge/SherpaOnnx+Assets.h"
#import "assets/core/OdrDelivery.h"
#import "fileio/FileIOResolver.h"
#import "videobuffer/VideoMemoryPressure.h"
#import "sherpa-onnx-archive-helper.h"
#import <React/RCTLog.h>
#import <AVFoundation/AVFoundation.h>
#import "audio/session/PaAudioSessionCoordinator.h"
#include "pcm/PcmPlayerRegistry.h"
#include "AudioRegistry.h"
#include "TextRegistry.h"
#include "SegmentRegistry.h"
#include "SegmentLinkMapRegistry.h"
#include "ort/CoreMlConfig.h"
#include "sherpa-onnx/c-api/c-api.h"
#if __has_include("SherpaOnnx-Swift.h")
#import "SherpaOnnx-Swift.h"
#endif

// Defined in SherpaOnnx+PipelineAudioMic.mm
extern void paMicStopQueue(void);
// ios/punctuation/bridge/SherpaOnnx+OfflinePunctuation.mm
extern "C" void sherpaonnx_punct_offline_invalidate_all(void);
extern "C" void sherpaonnx_punct_online_invalidate_all(void);
// ios/textbuffer/bridge/SherpaOnnx+TextBuffer.mm
extern "C" void txt_set_partial_event_module(SherpaOnnx *module);

@interface SherpaOnnx (JSI)
- (BOOL)autoInstallJSI;
@end

@implementation SherpaOnnx

+ (NSString *)moduleName
{
    return @"SherpaOnnx";
}

- (instancetype)init
{
    self = [super initWithDisabledObservation];
    if (self) {
        txt_set_partial_event_module(self);
        [self autoInstallJSI];
        // Compiled Core ML models live under Caches (the OS may purge them; that
        // only costs one recompile).
        NSString *caches = NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES).firstObject;
        if (caches.length > 0) {
            sherpa_onnx::SetCoreMlCacheRoot(
                std::string([[caches stringByAppendingPathComponent:@"sherpa-onnx/coreml"] UTF8String]));
        }
        sherpa_onnx::SetCoreMlRuntimeIdentity(std::string(SherpaOnnxGetVersionStr()) + " " +
                                              SherpaOnnxGetGitSha1());
        // Memory pressure is reported whether or not a video buffer exists.
        SherpaVideoInstallMemoryPressureObserver();
        __weak SherpaOnnx *weakSelf = self;
        SherpaMemoryPressureSetHandler(^(NSDictionary *payload) {
            dispatch_async(dispatch_get_main_queue(), ^{
                [weakSelf sendEventWithName:@"sherpaMemoryPressure" body:payload];
            });
        });
        pa_configure_cache_dir([NSTemporaryDirectory() UTF8String]);
        pa_configure_threshold([[NSProcessInfo processInfo] physicalMemory]);
        // Sweep orphaned mmap temp files from previous sessions
        pa_sweepOrphanedTempFiles();
        // Sweep orphaned orchestration temp files from previous sessions
        pa_cleanupOrphanedOrchestrationFiles();
    }
    return self;
}

- (void)invalidate
{
    SherpaMemoryPressureSetHandler(nil);
    txt_set_partial_event_module(nil);
    paMicStopQueue();
    sherpaonnx_punct_offline_invalidate_all();
    sherpaonnx_punct_online_invalidate_all();
    txt_release_all_entries();
    seg_release_all_entries();
    slm_release_all_link_maps();
    pcmPlayerDestroyAll();
    [[PaAudioSessionCoordinator shared] resetAll];
    [super invalidate];
}

- (void)setBridge:(RCTBridge *)bridge
{
    [super setBridge:bridge];
    [self autoInstallJSI];
}

- (std::shared_ptr<facebook::react::TurboModule>)getTurboModule:
    (const facebook::react::ObjCTurboModule::InitParams &)params
{
    return std::make_shared<facebook::react::NativeSherpaOnnxSpecJSI>(params);
}

- (NSArray<NSString *> *)supportedEvents
{
    return @[ @"extractArchiveProgress", @"pipelineLiveAudioChunk", @"pipelineLiveAudioError", @"pipelineLiveTextPartial", @"pipelineLiveTextError", @"pipelineLiveTextSegmentAppended", @"pipelineLiveSegmentAppended", @"pipelineLiveSegmentError", @"fileIOProgress", @"decodeProgress", @"decodeComplete", @"audioSaveProgress", @"visualizationProgress", @"ttsGenerateProgress", @"streamingPipelineCompleted", @"pcmPlayerEnded", @"pcmPlayerPosition", @"vadEvent", @"diarizationProgress", @"SherpaOnnxDiarizationEvent", @"sherpaForegroundDownloadBegin", @"sherpaForegroundDownloadProgress", @"sherpaForegroundDownloadComplete", @"sherpaForegroundDownloadError", @"sherpaAssetPackDeliveryProgress", @"SherpaOnnxImageProgress", @"SherpaOnnxImageLiveEvent", @"SherpaOnnxOcrProgress", @"SherpaOnnxPdfProgress", @"SherpaOnnxDocProgress", @"SherpaOnnxVideoEvent", @"SherpaOnnxVideoPreviewEvent", @"SherpaOnnxCodecEvent", @"sherpaMemoryPressure" ];
}

- (void)addListener:(NSString *)eventName
{
    (void)eventName;
}

- (void)removeListeners:(double)count
{
    (void)count;
}

- (void)resolveBundledAssetPath:(NSString *)relativePath
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
    if (!relativePath || relativePath.length == 0) {
        reject(@"ASSETS_PATH_REQUIRED", @"Relative path is required", nil);
        return;
    }

    NSError *error = nil;
    NSString *resolvedPath = [self resolveAssetPath:relativePath error:&error];

    if (error) {
        reject(@"ASSETS_PATH_RESOLVE_FAILED", error.localizedDescription, error);
        return;
    }

    resolve(resolvedPath);
}

- (void)testSherpaInit:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        resolve(@"Sherpa ONNX loaded!");
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during test: %@", exception.reason];
        reject(@"TEST_INIT_FAILED", errorMsg, nil);
    }
}

// QNN (Qualcomm NPU) is Android-only; on iOS the build never has QNN support.
- (void)getQnnSupport:(NSString *)modelBase64
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
    resolve(@{ @"providerCompiled": @NO, @"hasAccelerator": @NO, @"canInit": @NO });
}

- (void)getDeviceQnnSoc:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    resolve(@{ @"soc": [NSNull null], @"isSupported": @NO });
}

// NNAPI is Android-only; on iOS we always return no support.
- (void)getNnapiSupport:(NSString *)modelBase64
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    resolve(@{ @"providerCompiled": @NO, @"hasAccelerator": @NO, @"canInit": @NO });
}

static BOOL SherpaOrtHasProvider(const char *name) {
    for (const std::string &p : sherpa_onnx::OrtAvailableProviders()) {
        if (p == name) return YES;
    }
    return NO;
}

static std::vector<uint8_t> SherpaDecodeModelBase64(NSString *modelBase64) {
    if (modelBase64.length == 0) return {};
    NSData *data = [[NSData alloc] initWithBase64EncodedString:modelBase64
                                                       options:NSDataBase64DecodingIgnoreUnknownCharacters];
    if (data.length == 0) return {};
    const auto *bytes = static_cast<const uint8_t *>(data.bytes);
    return std::vector<uint8_t>(bytes, bytes + data.length);
}

// XNNPACK on iOS: providerCompiled is whether the bundled ONNX Runtime lists XNNPACK (no probe).
- (void)getXnnpackSupport:(NSString *)modelBase64
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    const BOOL compiled = SherpaOrtHasProvider("XnnpackExecutionProvider");
    resolve(@{ @"providerCompiled": @(compiled), @"hasAccelerator": @NO, @"canInit": @NO });
}

// Core ML (iOS 15+ with ONNX Runtime 1.28):
// - providerCompiled: CoreMLExecutionProvider is in ONNX Runtime's provider list.
// - hasAccelerator: the Apple Neural Engine (availableComputeDevices on iOS 17+,
//   the A12+ hardware rule before; false on the simulator).
// - canInit: a session with the SDK's Core ML options that really compiles a Core
//   ML model (embedded fp32 MatMul + Add + Relu, run and checked against cpu; or
//   the given model, built only). Without modelBase64 the answer is cached.
- (void)getCoreMlSupport:(NSString *)modelBase64
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    BOOL hasANE = NO;
#if __has_include("SherpaOnnx-Swift.h")
    if ([SherpaOnnxCoreMLHelper respondsToSelector:@selector(hasAppleNeuralEngine)]) {
        hasANE = [SherpaOnnxCoreMLHelper hasAppleNeuralEngine];
    }
#endif
    static dispatch_once_t once;
    static BOOL cachedCanInit = NO;
    static BOOL cachedCompiled = NO;
    std::vector<uint8_t> model = SherpaDecodeModelBase64(modelBase64);
    if (modelBase64.length > 0 && model.empty()) {
        reject(@"PROVIDER_COREML_PROBE_FAILED", @"modelBase64 is not valid base64", nil);
        return;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        BOOL compiled = NO;
        BOOL canInit = NO;
        const std::string scratch = std::string([NSTemporaryDirectory() UTF8String]);
        if (model.empty()) {
            dispatch_once(&once, ^{
                const sherpa_onnx::CoreMlProbeResult r = sherpa_onnx::ProbeCoreMl({}, scratch);
                cachedCompiled = r.provider_compiled ? YES : NO;
                cachedCanInit = r.can_init() ? YES : NO;
            });
            compiled = cachedCompiled;
            canInit = cachedCanInit;
        } else {
            const sherpa_onnx::CoreMlProbeResult r = sherpa_onnx::ProbeCoreMl(model, scratch);
            compiled = r.provider_compiled ? YES : NO;
            canInit = r.can_init() ? YES : NO;
        }
        resolve(@{
            @"providerCompiled": @(compiled),
            @"hasAccelerator": @(hasANE),
            @"canInit": @(canInit),
        });
    });
}

- (void)probeArchive:(NSString *)sourcePath
       expectedBytes:(NSNumber *)expectedBytes
             resolve:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject
{
    (void)reject;
    SherpaOnnxArchiveHelper *helper = [SherpaOnnxArchiveHelper new];
    resolve([helper probe:sourcePath expectedBytes:expectedBytes]);
}

- (void)extractArchive:(NSString *)sourcePath
            targetPath:(NSString *)targetPath
                 force:(BOOL)force
           skipEntries:(double)skipEntries
           operationId:(NSString *)operationId
showNotificationsEnabled:(NSNumber *)showNotificationsEnabled
     notificationTitle:(NSString *)notificationTitle
      notificationText:(NSString *)notificationText
    skipIntegrityProbe:(NSNumber *)skipIntegrityProbe
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject
{
    (void)showNotificationsEnabled;
    (void)notificationTitle;
    (void)notificationText;
    const BOOL skipProbe = skipIntegrityProbe != nil && [skipIntegrityProbe boolValue];
    SherpaOnnxArchiveHelper *helper = [SherpaOnnxArchiveHelper new];
    NSDictionary *result = [helper extract:sourcePath
                                targetPath:targetPath
                                     force:force
                               skipEntries:(int)skipEntries
                               operationId:operationId
                        skipIntegrityProbe:skipProbe
                                  progress:^(long long bytes, long long totalBytes, double percent, int entryIndex) {
        [self sendEventWithName:@"extractArchiveProgress"
                           body:@{ @"sourcePath": sourcePath,
                                   @"operationId": operationId ?: @"",
                                   @"bytes": @(bytes),
                                   @"totalBytes": @(totalBytes),
                                   @"percent": @(percent),
                                   @"entryIndex": @(entryIndex) }];
    }];
    resolve(result);
}

- (void)extractArchiveFromAsset:(NSString *)assetPath
                     targetPath:(NSString *)targetPath
                          force:(BOOL)force
                    skipEntries:(double)skipEntries
                    operationId:(NSString *)operationId
       showNotificationsEnabled:(NSNumber *)showNotificationsEnabled
              notificationTitle:(NSString *)notificationTitle
               notificationText:(NSString *)notificationText
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
    (void)force;
    (void)skipEntries;
    (void)operationId;
    (void)showNotificationsEnabled;
    (void)notificationTitle;
    (void)notificationText;
    resolve(@{
        @"success": @NO,
        @"paused": @NO,
        @"lastEntryIndex": @(-1),
        @"lastEntryPath": @"",
        @"bytesExtracted": @(0),
        @"reason": @"Not supported on iOS; use path-based extraction.",
    });
}

- (void)cancelExtraction:(NSString *)operationId
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    [SherpaOnnxArchiveHelper cancelOperation:operationId];
    resolve(nil);
}

- (void)computeFileSha256:(NSString *)filePath
             resolve:(RCTPromiseResolveBlock)resolve
             reject:(RCTPromiseRejectBlock)reject
{
    SherpaOnnxArchiveHelper *helper = [SherpaOnnxArchiveHelper new];
    NSError *error = nil;
    NSString *digest = [helper computeFileSha256:filePath error:&error];
    if (error || !digest) {
        reject(@"DOWNLOAD_CHECKSUM_FAILED", error.localizedDescription ?: @"Failed to compute SHA-256", error);
        return;
    }
    resolve(digest);
}

- (void)getAssetPackPath:(NSString *)packName
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    NSString *path = [[SherpaOnnxOdrDelivery shared] assetPackModelsPath:packName];
    if (path.length > 0) {
        resolve(path);
    } else {
        resolve([NSNull null]);
    }
}

- (void)listApkAssetPaths:(NSString *)assetPrefix
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    // APK AssetManager listing is Android-only.
    resolve(@[]);
}

- (void)listOdrDeliverySnapshot:(NSString *)tag
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
    [[SherpaOnnxOdrDelivery shared] listOdrDeliverySnapshot:tag
                                                resolve:resolve
                                                 reject:reject];
}

// ─── FileSource helpers ──────────────────────────────────────────────

- (void)resolveAppBaseDir:(NSString *)base
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    NSString *dirPath = nil;
    if ([base isEqualToString:@"cache"]) {
        dirPath = [NSSearchPathForDirectoriesInDomains(NSCachesDirectory, NSUserDomainMask, YES) firstObject];
    } else if ([base isEqualToString:@"documents"]) {
        dirPath = [NSSearchPathForDirectoriesInDomains(NSDocumentDirectory, NSUserDomainMask, YES) firstObject];
    } else if ([base isEqualToString:@"files"]) {
        dirPath = [NSSearchPathForDirectoriesInDomains(NSApplicationSupportDirectory, NSUserDomainMask, YES) firstObject];
    } else if ([base isEqualToString:@"tmp"]) {
        dirPath = NSTemporaryDirectory();
    } else if ([base isEqualToString:@"externalFiles"]) {
        reject(kFIOErrUnsupportedOnPlatform, @"externalFiles is not supported on iOS", nil);
        return;
    } else if ([base isEqualToString:@"apkAsset"]) {
        reject(kFIOErrUnsupportedOnPlatform,
               @"apkAsset is Android-only and does not map to an iOS app base directory",
               nil);
        return;
    } else if ([base isEqualToString:@"appBundle"]) {
        reject(kFIOErrUnsupportedOnPlatform,
               @"appBundle does not map to an iOS sandbox directory. Use FileSource app:appBundle for reads.",
               nil);
        return;
    } else {
        reject(kFIOErrUnsupportedLocationKind,
               [NSString stringWithFormat:@"Unknown AppBaseDir: %@", base], nil);
        return;
    }
    if (!dirPath) {
        reject(kFIOErrResolveError, @"Could not resolve directory", nil);
        return;
    }

    // Ensure the directory exists and reject if creation fails.
    NSFileManager *fm = [NSFileManager defaultManager];
    BOOL isDirectory = NO;
    BOOL exists = [fm fileExistsAtPath:dirPath isDirectory:&isDirectory];
    if (exists && !isDirectory) {
        reject(kFIOErrResolveError,
               [NSString stringWithFormat:@"Resolved app base path is not a directory: %@", dirPath],
               nil);
        return;
    }
    if (!exists) {
        NSError *createError = nil;
        BOOL created = [fm createDirectoryAtPath:dirPath
                     withIntermediateDirectories:YES
                                      attributes:nil
                                           error:&createError];
        if (!created) {
            reject(kFIOErrWriteError,
                   [NSString stringWithFormat:@"Failed to create app base directory: %@", dirPath],
                   createError);
            return;
        }
    }

    resolve(dirPath);
}

- (void)getAvailableProviders:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    @try {
        NSMutableArray<NSString *> *providers = [NSMutableArray array];
        for (const std::string &p : sherpa_onnx::OrtAvailableProviders()) {
            [providers addObject:[NSString stringWithUTF8String:p.c_str()]];
        }
        if (providers.count == 0) {
            [providers addObject:@"CPUExecutionProvider"];
        }
        resolve(providers);
    } @catch (NSException *exception) {
        NSString *errorMsg = [NSString stringWithFormat:@"Failed to get providers: %@", exception.reason];
        reject(@"PROVIDER_LIST_FAILED", errorMsg, nil);
    }
}

- (void)readAssetFileAsUtf8:(NSString *)assetPath
                    resolve:(RCTPromiseResolveBlock)resolve
                     reject:(RCTPromiseRejectBlock)reject
{
    // Validate assetPath to prevent path traversal: reject any path that
    // contains "..", is absolute, or uses backslashes.
    if ([assetPath containsString:@".."] ||
        [assetPath hasPrefix:@"/"] ||
        [assetPath hasPrefix:@"\\"] ||
        [assetPath containsString:@"\\"]) {
        reject(@"ASSETS_READ_FAILED",
               [NSString stringWithFormat:@"Invalid asset path: %@", assetPath],
               nil);
        return;
    }
    NSString *fullPath = nil;
    NSBundle *mainBundle = [NSBundle mainBundle];
    NSString *assetDir = [assetPath stringByDeletingLastPathComponent];
    NSString *assetNameWithExt = [assetPath lastPathComponent];
    NSString *assetName = [assetNameWithExt stringByDeletingPathExtension];
    NSString *assetExt = [assetNameWithExt pathExtension];

    // 1) App bundle: regular nested path (keeps generic asset support)
    NSString *mainPath = [mainBundle pathForResource:assetName
                                              ofType:assetExt.length > 0 ? assetExt : nil
                                         inDirectory:assetDir.length > 0 ? assetDir : nil];
    if (mainPath.length > 0) {
        fullPath = mainPath;
    }

    // 2) CocoaPods resource bundle: files are flattened into bundle root
    if (!fullPath) {
        NSString *resBundlePath = [mainBundle pathForResource:@"SherpaOnnxResources"
                                                       ofType:@"bundle"];
        if (resBundlePath.length > 0) {
            NSBundle *resBundle = [NSBundle bundleWithPath:resBundlePath];
            if (resBundle) {
                NSString *bundleRootPath = [resBundle pathForResource:assetName
                                                                ofType:assetExt.length > 0 ? assetExt : nil];
                if (bundleRootPath.length > 0) {
                    fullPath = bundleRootPath;
                }
            }
        }
    }

    if (!fullPath) {
        reject(@"ASSETS_READ_FAILED",
               [NSString stringWithFormat:@"Failed to locate asset %@", assetPath],
               nil);
        return;
    }

    NSError *error = nil;
    NSString *content = [NSString stringWithContentsOfFile:fullPath
                                                   encoding:NSUTF8StringEncoding
                                                      error:&error];
    if (error || content == nil) {
        reject(@"ASSETS_READ_FAILED",
               [NSString stringWithFormat:@"Failed to read asset %@ at %@: %@",
                assetPath,
                fullPath,
                error.localizedDescription ?: @"Unknown error"],
               error);
        return;
    }

    resolve(content);
}

@end
