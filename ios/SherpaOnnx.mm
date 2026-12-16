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
#import "videobuffer/SherpaOnnx+VideoModule.h"
#import "sherpa-onnx-archive-helper.h"
#import <React/RCTLog.h>
#import <AVFoundation/AVFoundation.h>
#import "audio/session/PaAudioSessionCoordinator.h"
#include "SoShutdown.h"
#include "pipeline/bridge/SherpaOnnx+StreamingPipelineCompletion.h"
#include "audio-tagging/core/AudioTaggingBridgeState.h"
#include "diarization/core/DiarizationBridgeState.h"
#include "enhancement/core/EnhancementBridgeState.h"
#include "kws/core/KwsBridgeState.h"
#include "ocr/core/OcrBridgeState.h"
#include "slid/core/LanguageIdBridgeState.h"
#include "speaker-embedding-registry.h"
#include "tts/engine/TtsEngineStore.h"
#include "pcm/PcmPlayerRegistry.h"
#include "AudioRegistry.h"
#include "TextRegistry.h"
#include "SegmentRegistry.h"
#include "SegmentLinkMapRegistry.h"
#include "ort/CoreMlConfig.h"
#include "ort/ProviderProbe.h"
#include "ort/QnnRuntime.h"
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#if __has_include("SherpaOnnx-Swift.h")
#import "SherpaOnnx-Swift.h"
#endif

// Defined in SherpaOnnx+PipelineAudioMic.mm
extern void paMicStopQueue(void);
extern void paMicInstallSessionHandler(SherpaOnnx *module);
extern "C" void paCancelAllDecodes(void);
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

static NSURL *SherpaNoBackupURL(void)
{
    NSURL *support = [[NSFileManager defaultManager] URLsForDirectory:NSApplicationSupportDirectory
                                                            inDomains:NSUserDomainMask].firstObject;
    return [support URLByAppendingPathComponent:@"sherpa-onnx-nobackup" isDirectory:YES];
}

static NSString *SherpaQnnNoBackupPath(void)
{
    static NSString *excludedPath;
    @synchronized (SherpaOnnx.class) {
        if (excludedPath) return excludedPath;

        NSFileManager *manager = [NSFileManager defaultManager];
        NSURL *root = SherpaNoBackupURL();
        if (!root) return @"";

        NSError *error = nil;
        BOOL isDirectory = NO;
        [manager fileExistsAtPath:root.path isDirectory:&isDirectory];
        if (!isDirectory) {
            [manager createDirectoryAtURL:root withIntermediateDirectories:YES attributes:nil error:&error];
            [manager fileExistsAtPath:root.path isDirectory:&isDirectory];
        }
        if (!isDirectory) {
            RCTLogWarn(@"[SherpaOnnx] Could not create QNN storage: %@", error);
            return @"";
        }

        if ([root setResourceValue:@YES forKey:NSURLIsExcludedFromBackupKey error:&error]) {
            excludedPath = root.path;
        } else {
            RCTLogWarn(@"[SherpaOnnx] Could not exclude QNN storage from backup: %@", error);
        }
        return root.path;
    }
}

- (facebook::react::ModuleConstants<JS::NativeSherpaOnnx::Constants::Builder>)constantsToExport
{
    return [self getConstants];
}

- (facebook::react::ModuleConstants<JS::NativeSherpaOnnx::Constants::Builder>)getConstants
{
    using Constants = JS::NativeSherpaOnnx::Constants;
    return (facebook::react::ModuleConstants<Constants::Builder>)
        facebook::react::typedConstants<Constants>({.noBackupDir = SherpaQnnNoBackupPath()});
}

static int SherpaRenameQnnStorageEntry(NSString *relativePath)
{
    NSArray<NSString *> *segments = [relativePath componentsSeparatedByString:@"/"];
    if (segments.count < 2 || segments.count > 3 || ![segments[0] isEqualToString:@"sources"]) {
        return EINVAL;
    }
    NSCharacterSet *nul = [NSCharacterSet characterSetWithRange:NSMakeRange(0, 1)];
    for (NSString *segment in segments) {
        if (segment.length == 0 || [segment isEqualToString:@"."] || [segment isEqualToString:@".."] ||
            [segment containsString:@"\\"] || [segment rangeOfCharacterFromSet:nul].location != NSNotFound) {
            return EINVAL;
        }
    }

    NSURL *documents = [[NSFileManager defaultManager] URLsForDirectory:NSDocumentDirectory
                                                             inDomains:NSUserDomainMask].firstObject;
    NSString *from = [documents.URLByResolvingSymlinksInPath.path
        stringByAppendingPathComponent:[@"sherpa-onnx/models/qnn" stringByAppendingPathComponent:relativePath]];
    NSURL *support = SherpaNoBackupURL().URLByDeletingLastPathComponent;
    NSString *to = [support.URLByResolvingSymlinksInPath.path
        stringByAppendingPathComponent:[@"sherpa-onnx-nobackup/models/qnn" stringByAppendingPathComponent:relativePath]];
    if (!from || !to) return ENOENT;

    struct stat status;
    for (NSString *parent in @[from.stringByDeletingLastPathComponent, to.stringByDeletingLastPathComponent]) {
        if (stat(parent.fileSystemRepresentation, &status) != 0) return errno;
        if (!S_ISDIR(status.st_mode)) return ENOTDIR;
        if (![parent isEqualToString:parent.stringByResolvingSymlinksInPath]) return ELOOP;
    }

    if (lstat(from.fileSystemRepresentation, &status) != 0) return errno;
    if (S_ISLNK(status.st_mode)) return ELOOP;
    NSString *name = segments.lastObject;
    BOOL sidecar = segments.count == 3 &&
        ([name hasSuffix:@".tar.bz2"] || [name hasSuffix:@".onnx"] ||
         ([name hasSuffix:@".json"] && ([name hasPrefix:@".download-state-"] ||
          [name hasPrefix:@".download-failed-"] || [name hasPrefix:@".extraction-state-"])));
    if (!S_ISDIR(status.st_mode) && !(sidecar && S_ISREG(status.st_mode))) return ENOTDIR;

    if (renamex_np(from.fileSystemRepresentation, to.fileSystemRepresentation, RENAME_EXCL) != 0) return errno;
    return 0;
}

- (instancetype)init
{
    self = [super initWithDisabledObservation];
    if (self) {
        try {
            _pipelineInvalidated = sherpaonnx::SoNewPipelineInvalidation();
        } catch (...) {
            NSLog(@"[SherpaOnnx] Failed to allocate pipeline invalidation token");
            return nil;
        }
        txt_set_partial_event_module(self);
        paMicInstallSessionHandler(self);
        [self autoInstallJSI];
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
    // Watchers stop their workers off the module method queue, including late starts.
    if (_pipelineInvalidated) _pipelineInvalidated->store(true);
    SoInvalidateStep("video events", [self] { UnbindVideoModule(self); });
    SoInvalidateStep("memory pressure", [] { SherpaMemoryPressureSetHandler(nil); });
    SoInvalidateStep("text events", [] { txt_set_partial_event_module(nil); });
    SoInvalidateStep("mic events", [] { paMicInstallSessionHandler(nil); });
    SoInvalidateStep("mic", paMicStopQueue);
    SoInvalidateStep("decodes", paCancelAllDecodes);

    SoInvalidateStep("TTS runs", [] { sherpaonnx::TtsRuns().StopEverything(); });
    SoInvalidateStep("diarization runs", [] { sherpaonnx::DiarizationRuns().StopEverything(); });
    SoInvalidateStep("embedding runs", [] { sherpaonnx::SpeakerEmbeddingRuns().StopEverything(); });
    SoInvalidateStep("OCR runs", [] { sherpa_onnx::ocr::OcrRuns().StopEverything(); });

    sherpaonnx_stt_invalidate_all();
    sherpaonnx_online_stt_invalidate_all();
    SoShutdownEngines("TTS", g_tts_engines);
    sherpaonnx_vad_invalidate_all();
    SoShutdownEngines("KWS", KwsEngines());
    SoShutdownEngines("language ID", SlidEngines());
    SoShutdownEngines("audio tagging", AudioTaggingEngines());
    SoShutdownEngines("enhancement offline", sherpaonnx::enhancement::bridge::g_enhancement_engines);
    SoShutdownEngines("enhancement online", sherpaonnx::enhancement::bridge::g_online_enhancement_engines);
    sherpaonnx_separation_invalidate_all();
    SoShutdownEngines("diarization offline", DiarizationOfflineEngines());
    SoShutdownEngines("diarization streaming", DiarizationStreamingEngines());
    SoShutdownEngines("OCR", OcrEngines());
    SoShutdownEngines("speaker embedding extractors", sherpaonnx::SpeakerEmbeddingExtractors());
    SoShutdownEngines("speaker embedding managers", sherpaonnx::SpeakerEmbeddingManagers());
    sherpaonnx_punct_offline_invalidate_all();
    sherpaonnx_punct_online_invalidate_all();
    sherpaonnx_alignment_invalidate();

    SoInvalidateStep("text buffers", [] { txt_release_all_entries(); });
    SoInvalidateStep("segment buffers", [] { seg_release_all_entries(); });
    SoInvalidateStep("segment link maps", [] { slm_release_all_link_maps(); });
    SoInvalidateStep("PCM players", [] { pcmPlayerDestroyAll(); });
    SoInvalidateStep("audio session", [] { [[PaAudioSessionCoordinator shared] resetAll]; });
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
    return @[ @"extractArchiveProgress", @"pipelineLiveAudioChunk", @"pipelineLiveAudioError", @"pipelineLiveMicEvent", @"pipelineAudioInputsChanged", @"pipelineLiveTextPartial", @"pipelineLiveTextSegmentAppended", @"pipelineLiveSegmentAppended", @"fileIOProgress", @"decodeProgress", @"decodeComplete", @"audioSaveProgress", @"visualizationProgress", @"ttsGenerateProgress", @"streamingPipelineCompleted", @"pcmPlayerEnded", @"pcmPlayerPosition", @"vadEvent", @"diarizationProgress", @"separationProgress", @"SherpaOnnxDiarizationEvent", @"sherpaForegroundDownloadBegin", @"sherpaForegroundDownloadProgress", @"sherpaForegroundDownloadComplete", @"sherpaForegroundDownloadError", @"sherpaAssetPackDeliveryProgress", @"SherpaOnnxImageProgress", @"SherpaOnnxImageLiveEvent", @"SherpaOnnxOcrProgress", @"SherpaOnnxPdfProgress", @"SherpaOnnxDocProgress", @"SherpaOnnxVideoEvent", @"SherpaOnnxVideoPreviewEvent", @"SherpaOnnxCodecEvent", @"sherpaMemoryPressure" ];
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

// The shared native provider probe (ort/ProviderProbe.h), one call for every provider. It
// resolves { providerCompiled, hasAccelerator, canInit, reason?, message? }; the Android
// bridge resolves the same fields. `provider` is `<name>` or `<name>:<file>` (the entries
// engines take); an entry that names another provider is PROVIDER_INVALID_REQUEST. Without
// `modelBase64` the probe's built-in model is used. `acceleratorHint` is the bridge's answer
// for an accelerator native code cannot see (the Neural Engine), -1 when there is none.
static std::vector<uint8_t> SherpaDecodeModelBase64(NSString *modelBase64);

static void SherpaProbeProvider(NSString *name,
                                NSString *label,
                                NSString *modelBase64,
                                NSString *provider,
                                int acceleratorHint,
                                RCTPromiseResolveBlock resolve,
                                RCTPromiseRejectBlock reject)
{
    NSString *code = [NSString stringWithFormat:@"PROVIDER_%@_PROBE_FAILED", label];
    NSString *trimmed = [provider stringByTrimmingCharactersInSet:[NSCharacterSet whitespaceAndNewlineCharacterSet]];
    NSString *entry = trimmed.length > 0 ? trimmed : name;
    const sherpa_onnx::ProviderSpec spec = sherpa_onnx::ParseProviderSpec(std::string([entry UTF8String]));
    if (spec.name != std::string([name UTF8String])) {
        reject(@"PROVIDER_INVALID_REQUEST",
               [NSString stringWithFormat:@"The %@ probe takes '%@' or '%@:<file>', not '%@'", name, name, name, entry],
               nil);
        return;
    }
    dispatch_async(dispatch_get_global_queue(QOS_CLASS_USER_INITIATED, 0), ^{
        sherpa_onnx::ProviderProbeRequest request;
        request.provider = std::string([entry UTF8String]);
        request.accelerator_hint = acceleratorHint;
        if (modelBase64.length > 0) {
            // Decoded here, off the module thread. The bytes are moved into the request (the
            // NSData is released before the probe loads anything), so one copy stays alive.
            @autoreleasepool {
                request.model = SherpaDecodeModelBase64(modelBase64);
            }
            if (request.model.empty()) {
                reject(code, @"modelBase64 is not valid base64", nil);
                return;
            }
        }
        const sherpa_onnx::ProviderProbeResult r = sherpa_onnx::ProbeProvider(request);
        NSMutableDictionary *out = [NSMutableDictionary dictionaryWithDictionary:@{
            @"providerCompiled": @(r.provider_compiled),
            @"hasAccelerator": @(r.has_accelerator),
            @"canInit": @(r.can_init),
        }];
        if (!r.reason.empty()) out[@"reason"] = [NSString stringWithUTF8String:r.reason.c_str()];
        if (!r.message.empty()) {
            NSString *message = [NSString stringWithUTF8String:r.message.c_str()];
            if (message != nil) out[@"message"] = message;
        }
        resolve(out);
    });
}

// QNN is Android-only: the probe answers `platform` here.
- (void)getQnnSupport:(NSString *)modelBase64
             provider:(NSString *)provider
              resolve:(RCTPromiseResolveBlock)resolve
               reject:(RCTPromiseRejectBlock)reject
{
    SherpaProbeProvider(@"qnn", @"QNN", modelBase64, provider, -1, resolve, reject);
}

// The device facts of the QNN check, from the shared native HostFacts (the same facts the provider
// pre-check reads); on iOS they say platform "ios" and no SoC.
- (void)getQnnDeviceFacts:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    const std::string json = sherpa_onnx::QnnDeviceFactsJson();
    NSData *data = [NSData dataWithBytes:json.data() length:json.size()];
    NSError *error = nil;
    id facts = [NSJSONSerialization JSONObjectWithData:data options:0 error:&error];
    if (![facts isKindOfClass:[NSDictionary class]]) {
        reject(@"PROVIDER_QNN_DEVICE_INFO_FAILED", @"Failed to read the QNN device facts", error);
        return;
    }
    resolve(facts);
}

// The QNN simulation is Android only: not available here.
- (void)setDebugQnnSimulation:(NSString *)spec
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    resolve(@NO);
}

- (void)getDebugQnnSimulation:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    resolve(@"");
}

// QNN is Android only: the runtime calls answer `platform` here (JS answers before it gets this far).
- (void)prepareQnnRuntime:(NSString *)skelDir
                   libDir:(NSString *)libDir
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    resolve(@{ @"ok": @NO, @"reason": @"platform", @"simulated": @NO });
}

- (void)probeQnnRuntime:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    resolve(@{ @"ok": @NO, @"reason": @"platform", @"simulated": @NO });
}

// NNAPI is Android-only: the probe answers `platform` here.
- (void)getNnapiSupport:(NSString *)modelBase64
               provider:(NSString *)provider
                resolve:(RCTPromiseResolveBlock)resolve
                 reject:(RCTPromiseRejectBlock)reject
{
    SherpaProbeProvider(@"nnapi", @"NNAPI", modelBase64, provider, -1, resolve, reject);
}

static std::vector<uint8_t> SherpaDecodeModelBase64(NSString *modelBase64) {
    if (modelBase64.length == 0) return {};
    NSData *data = [[NSData alloc] initWithBase64EncodedString:modelBase64
                                                       options:NSDataBase64DecodingIgnoreUnknownCharacters];
    if (data.length == 0) return {};
    const auto *bytes = static_cast<const uint8_t *>(data.bytes);
    return std::vector<uint8_t>(bytes, bytes + data.length);
}

// XNNPACK is part of the ONNX Runtime build on iOS and Android: the shared probe asks ONNX Runtime's
// provider list like for every other provider.
- (void)getXnnpackSupport:(NSString *)modelBase64
                 provider:(NSString *)provider
                  resolve:(RCTPromiseResolveBlock)resolve
                   reject:(RCTPromiseRejectBlock)reject
{
    SherpaProbeProvider(@"xnnpack", @"XNNPACK", modelBase64, provider, -1, resolve, reject);
}

// Core ML (iOS 15.1+ with ONNX Runtime 1.28):
// - providerCompiled: CoreMLExecutionProvider is in ONNX Runtime's provider list.
// - hasAccelerator: the Apple Neural Engine (availableComputeDevices on iOS 17+,
//   the A12+ hardware rule before; false on the simulator).
// - canInit: a session builds, Core ML took at least one node and its output matches cpu
//   (the given model, or the probe's built-in one). `provider` may be `coreml:<file>`.
- (void)getCoreMlSupport:(NSString *)modelBase64
                provider:(NSString *)provider
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    BOOL hasANE = NO;
#if __has_include("SherpaOnnx-Swift.h")
    if ([SherpaOnnxCoreMLHelper respondsToSelector:@selector(hasAppleNeuralEngine)]) {
        hasANE = [SherpaOnnxCoreMLHelper hasAppleNeuralEngine];
    }
#endif
    SherpaProbeProvider(@"coreml", @"COREML", modelBase64, provider, hasANE ? 1 : 0, resolve, reject);
}

/** Archive work runs here, off the module's serial method queue, so a cancel (and every other call)
 * is not blocked behind a long extraction. */
static dispatch_queue_t SherpaArchiveWorkQueue(void)
{
    return dispatch_get_global_queue(QOS_CLASS_UTILITY, 0);
}

- (void)probeArchive:(NSString *)sourcePath
       expectedBytes:(NSNumber *)expectedBytes
             resolve:(RCTPromiseResolveBlock)resolve
              reject:(RCTPromiseRejectBlock)reject
{
    (void)reject;
    dispatch_async(SherpaArchiveWorkQueue(), ^{
        SherpaOnnxArchiveHelper *helper = [SherpaOnnxArchiveHelper new];
        resolve([helper probe:sourcePath expectedBytes:expectedBytes]);
    });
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
    (void)reject;
    const BOOL skipProbe = skipIntegrityProbe != nil && [skipIntegrityProbe boolValue];
    // Registered on the method queue before the work is queued: a cancelExtraction that arrives
    // before the extraction starts is honoured (it then resolves paused).
    [SherpaOnnxArchiveHelper beginOperation:operationId];
    dispatch_async(SherpaArchiveWorkQueue(), ^{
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
    });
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
    dispatch_async(SherpaArchiveWorkQueue(), ^{
        SherpaOnnxArchiveHelper *helper = [SherpaOnnxArchiveHelper new];
        NSError *error = nil;
        NSString *digest = [helper computeFileSha256:filePath error:&error];
        if (error || !digest) {
            reject(@"DOWNLOAD_CHECKSUM_FAILED", error.localizedDescription ?: @"Failed to compute SHA-256", error);
            return;
        }
        resolve(digest);
    });
}

- (void)removeFileTree:(NSString *)path
               resolve:(RCTPromiseResolveBlock)resolve
                reject:(RCTPromiseRejectBlock)reject
{
    dispatch_async(SherpaArchiveWorkQueue(), ^{
        NSError *error = [SherpaOnnxArchiveHelper removeFileTree:path];
        if (error != nil) {
            NSString *code = error.userInfo[@"code"];
            reject(code.length > 0 ? code : @"FILEIO_WRITE_FAILED", error.localizedDescription, error);
            return;
        }
        resolve(nil);
    });
}

- (void)renameQnnStorageEntry:(NSString *)relativePath
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    dispatch_async(SherpaArchiveWorkQueue(), ^{
        int renameError = SherpaRenameQnnStorageEntry(relativePath);
        if (renameError != 0) {
            NSString *message = [NSString stringWithFormat:@"errno %d: %s", renameError, strerror(renameError)];
            RCTLogWarn(@"[SherpaOnnx] QNN storage rename failed for %@: %@", relativePath, message);
            NSError *error = [NSError errorWithDomain:NSPOSIXErrorDomain code:renameError userInfo:nil];
            reject(@"DOWNLOAD_QNN_STORAGE_RENAME_FAILED", message, error);
            return;
        }
        resolve(nil);
    });
}

- (void)getAssetPackPath:(NSString *)packName
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    dispatch_async(dispatch_get_main_queue(), ^{
        NSString *path = [[SherpaOnnxOdrDelivery shared] assetPackModelsPath:packName];
        resolve(path.length > 0 ? path : (id)[NSNull null]);
    });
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
        // The shared native list: lower-case provider names, the same on Android (ort/ProviderProbe.h).
        for (const std::string &p : sherpa_onnx::AvailableProviderNames()) {
            [providers addObject:[NSString stringWithUTF8String:p.c_str()]];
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
