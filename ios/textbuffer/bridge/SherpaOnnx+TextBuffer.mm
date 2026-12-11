/**
 * SherpaOnnx+TextBuffer.mm
 *
 * Unified pipeline text buffer registry for iOS.
 * Mirrors the Kotlin TextPipelineRegistry with two buffer kinds:
 * - OfflineTextEntry: immutable text (STT result, imported text)
 * - LiveTextEntry: streaming text with partial updates, recording/finished state machine
 *
 * Implements all TurboModule methods for text buffer lifecycle, getters, and release.
 */

#import "../../SherpaOnnx.h"
#include "CodedSplit.h"
#include "SoReject.h"
#include "TextRegistry.h"
#include "TxtJetsamCaps.h"
#include "TxtMetaBridge.h"
#import <React/RCTLog.h>
#include <mutex>
#include <unordered_map>
#include <vector>
#include <string>
#include <atomic>
#include <deque>
#include <algorithm>
#include <stdexcept>
#include <chrono>

// ==================== Error Codes ====================
static NSString *const kTxtErrBufferNotFound   = @"TEXT_BUFFER_NOT_FOUND";
static NSString *const kTxtErrInvalidArgument  = @"TEXT_INVALID_ARGUMENT";
static NSString *const kTxtErrAlreadyPopulated = @"TEXT_ALREADY_POPULATED";
static NSString *const kTxtErrSliceInvalid     = @"TEXT_SLICE_INVALID";
static NSString *const kTxtErrSliceTooLarge    = @"TEXT_SLICE_TOO_LARGE";
static NSString *const kTxtErrInternalError    = @"TEXT_INTERNAL_ERROR";

static const int kTxtMaxSliceCount = 16384;

/**
 * Rejects with the TEXT_* code of a shared text registry failure ("TEXT_<X>: message", split once
 * in the shared C++); an uncoded one is TEXT_INTERNAL_ERROR. Same codes as the Android bridge.
 */
static void txtRejectError(RCTPromiseRejectBlock reject, const std::string &error,
                           const char *fallbackMessage) {
    SoRejectCoded(so_coded_error_of(error, {"TEXT_"}, "TEXT_INTERNAL_ERROR", fallbackMessage), reject);
}

static void txtRejectWithStdException(RCTPromiseRejectBlock reject, const std::exception &e) {
    txtRejectError(reject, e.what() ? e.what() : "", "Unknown text buffer error");
}

/** Adds the listener that sends pipelineLiveTextSegmentAppended for each committed segment. */
static void txtBindSegmentEvents(SherpaOnnx *module, const std::shared_ptr<TxtLiveEntry> &entry);

// ==================== RN helpers (SoT lives in TextRegistry / Txt*) ====================

static NSDictionary *txtSpatialSpanToDict(const TxtSpatialSpan &span) {
    NSMutableArray *quad = [NSMutableArray arrayWithCapacity:8];
    for (int i = 0; i < 8; i++) {
        [quad addObject:@(span.quad[i])];
    }
    NSMutableDictionary *map = [@{
        @"utf16Start": @(span.utf16Start),
        @"utf16End": @(span.utf16End),
        @"level": [NSString stringWithUTF8String:span.level.c_str()] ?: @"line",
        @"sourceImageBufferId":
            [NSString stringWithUTF8String:span.sourceImageBufferId.c_str()] ?: @"",
        @"frameIndex": @(span.frameIndex),
        @"quad": quad,
        @"origin": [NSString stringWithUTF8String:span.origin.c_str()] ?: @"ocr",
    } mutableCopy];
    if (span.hasConfidence) map[@"confidence"] = @(span.confidence);
    if (span.hasPageNumber) map[@"pageNumber"] = @(span.pageNumber);
    if (span.hasPtsUs) map[@"ptsUs"] = @((double)span.ptsUs);
    if (span.hasPageWidth) map[@"pageWidth"] = @(span.pageWidth);
    if (span.hasPageHeight) map[@"pageHeight"] = @(span.pageHeight);
    if (span.hasSectionIndex) map[@"sectionIndex"] = @(span.sectionIndex);
    if (!span.href.empty()) {
        map[@"href"] = [NSString stringWithUTF8String:span.href.c_str()] ?: @"";
    }
    return map;
}

static NSDictionary *txtOfflineToDict(const TxtOfflineEntry &entry) {
    return @{
        @"bufferId": [NSString stringWithUTF8String:entry.bufferId.c_str()],
        @"kind": @"offlineTextBuffer",
        @"state": @"immutable",
        @"utf16Length": @(entry.utf16Length()),
        @"tokenCount": @(entry.tokenCount()),
        @"timestampCount": @(entry.timestampCount()),
        @"durationCount": @(entry.durationCount()),
        @"spatialSpanCount": @(entry.spatialSpanCount()),
        @"hasLang": @(entry.hasLang()),
        @"hasEmotion": @(entry.hasEmotion()),
        @"hasEvent": @(entry.hasEvent()),
        @"hasSpatialSpans": @(entry.hasSpatialSpans()),
    };
}

static NSDictionary *txtLiveToDict(TxtLiveEntry &entry) {
    std::string stateValue;
    int64_t totalChars = 0;
    bool enabled = false;
    {
        std::lock_guard<std::mutex> lock(entry.stateMutex);
        stateValue = entry.state == TxtLiveEntry::RECORDING ? "recording" : "finished";
        totalChars = entry.totalCharsWritten;
        enabled = entry.spoolEnabled();
    }
    std::string spoolModeRaw;
    bool ready = false;
    int64_t bytes = 0;
    std::string path;
    {
        std::lock_guard<std::mutex> lock(entry.spoolMutex);
        spoolModeRaw = TxtLiveEntry::spoolingModeRaw(entry.spoolingMode);
        ready = entry.spoolReady;
        bytes = entry.spoolBytes;
        path = entry.spoolPath;
    }
    NSMutableDictionary *dict = [@{
        @"bufferId": [NSString stringWithUTF8String:entry.bufferId.c_str()],
        @"kind": @"liveTextBuffer",
        @"state": [NSString stringWithUTF8String:stateValue.c_str()],
        @"totalCharsWritten": @(totalChars),
        @"revision": @(entry.revision.load()),
        @"segmentCount": @(entry.segmentCount()),
        @"spoolMode": [NSString stringWithUTF8String:spoolModeRaw.c_str()],
        @"spoolEnabled": @(enabled),
        @"spoolReady": @(ready),
        @"spoolBytes": @(bytes),
    } mutableCopy];
    if (!path.empty()) {
        dict[@"spoolPath"] = [NSString stringWithUTF8String:path.c_str()];
    }
    return dict;
}

static std::unordered_map<std::string, int64_t> g_txt_partial_last_emit_ms;
static std::mutex g_txt_partial_emit_mutex;
static __weak SherpaOnnx *g_txt_partial_event_module = nil;

static int64_t txt_now_ms() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

extern "C" void txt_set_partial_event_module(SherpaOnnx *module) {
    g_txt_partial_event_module = module;
}

static void txt_ios_partial_emit(
    const std::string &bufferId,
    const char *source,
    int utf16Length,
    int64_t revisionValue,
    int64_t partialEventMinIntervalMs
) {
    {
        std::lock_guard<std::mutex> emitLock(g_txt_partial_emit_mutex);
        int64_t nowMs = txt_now_ms();
        auto found = g_txt_partial_last_emit_ms.find(bufferId);
        if (found != g_txt_partial_last_emit_ms.end()) {
            if (partialEventMinIntervalMs > 0 &&
                (nowMs - found->second) < partialEventMinIntervalMs) {
                return;
            }
        }
        g_txt_partial_last_emit_ms[bufferId] = nowMs;
    }
    SherpaOnnx *bridge = g_txt_partial_event_module;
    if (bridge == nil) return;
    NSString *bid = [NSString stringWithUTF8String:bufferId.c_str()];
    NSString *src = source ? [NSString stringWithUTF8String:source] : @"unknown";
    dispatch_async(dispatch_get_main_queue(), ^{
        [bridge sendEventWithName:@"pipelineLiveTextPartial" body:@{
            @"liveBufferId": bid ?: @"",
            @"source": src ?: @"unknown",
            @"utf16Length": @(utf16Length),
            @"revision": @(revisionValue),
        }];
    });
}

__attribute__((constructor))
static void txt_register_partial_emit() {
    txt_set_partial_emit_fn(&txt_ios_partial_emit);
}

static void txt_emit_live_text_segment_event(
    SherpaOnnx *module,
    NSString *liveBufferId,
    const TextSegment &segment,
    int totalSegments
) {
    if (module == nil) return;

    NSMutableDictionary *body = [NSMutableDictionary dictionary];
    body[@"liveBufferId"] = liveBufferId ?: @"";
    body[@"totalSegments"] = @(totalSegments);
    body[@"source"] = [NSString stringWithUTF8String:segment.source.c_str()] ?: @"unknown";
    body[@"segmentIndex"] = @(segment.segmentIndex);
    body[@"utf16Length"] = @(txt_utf16_length(segment.text));

    dispatch_async(dispatch_get_main_queue(), ^{
        [module sendEventWithName:@"pipelineLiveTextSegmentAppended" body:body];
    });
}

// ==================== TurboModule Methods ====================

static void txtBindSegmentEvents(SherpaOnnx *module, const std::shared_ptr<TxtLiveEntry> &entry) {
    __weak SherpaOnnx *weakSelf = module;
    std::weak_ptr<TxtLiveEntry> weakEntry = entry;
    NSString *liveBufferId = SoNSString(entry->bufferId.c_str(), @"");
    entry->addCommitListener([weakSelf, weakEntry, liveBufferId](const TextSegment &segment) {
        SherpaOnnx *strongSelf = weakSelf;
        if (strongSelf == nil) return;
        int totalSegments = segment.segmentIndex + 1;
        if (auto strongEntry = weakEntry.lock()) {
            totalSegments = strongEntry->segmentCount();
        }
        txt_emit_live_text_segment_event(strongSelf, liveBufferId, segment, totalSegments);
    });
}

@implementation SherpaOnnx (TextBuffer)

- (void)createEmptyOfflineTextBuffer:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_empty_offline(&bufferId, &err)) entry = txt_get_offline_entry(bufferId);
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)createOfflineTextBufferFromLive:(NSString *)liveBufferId
                                   mode:(NSString *)mode
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    try {
        std::string liveId = [liveBufferId UTF8String] ?: "";
        std::string modeStr = mode ? [mode UTF8String] : "fullIfSpooled";
        // Shared create (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_INVALID_ARGUMENT for an
        // unknown mode, TEXT_SPOOL_* for a spool that cannot be read.
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_offline_from_live(liveId, modeStr, &bufferId, &err)) {
            entry = txt_get_offline_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer from live");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown createOfflineTextBufferFromLive error", nil);
    }
}

- (void)createOfflineTextBufferFromText:(NSString *)text
                                options:(NSDictionary *)options
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (text == nil) {
            reject(kTxtErrInvalidArgument, @"text is required", nil);
            return;
        }
        std::string lang;
        std::string emotion;
        std::string event;
        if (options != nil) {
            if ([options[@"lang"] isKindOfClass:[NSString class]]) {
                lang = [options[@"lang"] UTF8String] ?: "";
            }
            if ([options[@"emotion"] isKindOfClass:[NSString class]]) {
                emotion = [options[@"emotion"] UTF8String] ?: "";
            }
            if ([options[@"event"] isKindOfClass:[NSString class]]) {
                event = [options[@"event"] UTF8String] ?: "";
            }
        }
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtOfflineEntry> entry;
        if (txt_create_offline_from_text([text UTF8String] ?: "", lang, emotion, event, &bufferId, &err)) {
            entry = txt_get_offline_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create offline text buffer");
            return;
        }
        resolve(txtOfflineToDict(*entry));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)populateOfflineTextBufferIfEmpty:(NSString *)bufferId
                                    text:(NSString *)text
                                 options:(NSDictionary *)options
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
    @try {
        if (bufferId == nil || [bufferId length] == 0) {
            reject(kTxtErrInvalidArgument, @"bufferId is required", nil);
            return;
        }

        const std::string bid = [bufferId UTF8String] ?: "";
        const std::string t = text != nil ? ([text UTF8String] ?: "") : "";
        std::string lang;
        std::string emotion;
        std::string event;
        std::vector<std::string> tokens;
        std::vector<int64_t> timestamps;
        std::vector<int64_t> durations;
        if (options != nil) {
            if ([options[@"tokens"] isKindOfClass:[NSArray class]]) {
                for (id token in (NSArray *)options[@"tokens"]) {
                    tokens.push_back([token isKindOfClass:[NSString class]]
                                         ? std::string([(NSString *)token UTF8String] ?: "")
                                         : std::string());
                }
            }
            // Token times in µs.
            if ([options[@"timestampsUs"] isKindOfClass:[NSArray class]]) {
                for (id value in (NSArray *)options[@"timestampsUs"]) {
                    timestamps.push_back([value isKindOfClass:[NSNumber class]] ? (int64_t)llround([value doubleValue]) : 0);
                }
            }
            if ([options[@"durationsUs"] isKindOfClass:[NSArray class]]) {
                for (id value in (NSArray *)options[@"durationsUs"]) {
                    durations.push_back([value isKindOfClass:[NSNumber class]] ? (int64_t)llround([value doubleValue]) : 0);
                }
            }
            if ([options[@"lang"] isKindOfClass:[NSString class]]) {
                lang = [options[@"lang"] UTF8String] ?: "";
            }
            if ([options[@"emotion"] isKindOfClass:[NSString class]]) {
                emotion = [options[@"emotion"] UTF8String] ?: "";
            }
            if ([options[@"event"] isKindOfClass:[NSString class]]) {
                event = [options[@"event"] UTF8String] ?: "";
            }
        }

        std::string error;
        if (!txt_populate_offline_if_empty(
              bid,
              t,
              tokens,
              timestamps,
              durations,
              lang,
              emotion,
              event,
              &error
            )) {
            // The populate fails only for a missing or an already populated buffer.
            NSString *message = SoNSString(error.c_str(), @"Failed to populate offline text buffer");
            reject(txt_get_offline_entry(bid) ? kTxtErrAlreadyPopulated : kTxtErrBufferNotFound, message, nil);
            return;
        }

        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)createLiveTextBuffer:(JS::NativeSherpaOnnx::SpecCreateLiveTextBufferOptions &)options
                      resolve:(RCTPromiseResolveBlock)resolve
                       reject:(RCTPromiseRejectBlock)reject
{
    try {
        int windowMaxChars = 65536;
        int maxSegments = 4096;
        bool emitPartialEvents = false;
        int64_t partialEventMinIntervalMs = 0;
        std::string spoolingModeRaw;
        int64_t spoolingThresholdBytes = 0;
        std::string spoolingPath;
        bool spoolingTemporary = true;

        if (auto windowMaxCharsOpt = options.windowMaxChars()) {
            windowMaxChars = static_cast<int>(windowMaxCharsOpt.value());
        }
        if (auto maxSegmentsOpt = options.maxSegments()) {
            maxSegments = static_cast<int>(maxSegmentsOpt.value());
        }
        // Adaptive Jetsam clamp (TextBuffer only; ForceTight = harness).
        // Perf keep: docs/internal/textbuffer/performance/textbuffer-perf-plan.md (D-I3).
        (void)txt_ios_apply_jetsam_caps(&windowMaxChars, &maxSegments);
        if (auto emitPartialEventsOpt = options.emitPartialEvents()) {
            emitPartialEvents = emitPartialEventsOpt.value();
        }
        if (auto partialEventMinIntervalMsOpt = options.partialEventMinIntervalMs()) {
            partialEventMinIntervalMs = static_cast<int64_t>(partialEventMinIntervalMsOpt.value());
        }
        // Checked by the shared create (TEXT_INVALID_ARGUMENT for an unknown mode, as on Android).
        if (NSString *rawMode = options.spoolingMode()) {
            spoolingModeRaw = [rawMode UTF8String] ?: "";
        }
        if (auto spoolingThresholdBytesOpt = options.spoolingThresholdBytes()) {
            spoolingThresholdBytes = static_cast<int64_t>(spoolingThresholdBytesOpt.value());
        }
        if (NSString *path = options.spoolingPath()) {
            if (path.length > 0) {
                spoolingPath = [path UTF8String] ?: "";
            }
        }
        if (auto spoolingTemporaryOpt = options.spoolingTemporary()) {
            spoolingTemporary = spoolingTemporaryOpt.value();
        } else {
            spoolingTemporary = spoolingPath.empty();
        }

        // The shared create ignores the path when spooling is off.
        if (spoolingPath.empty()) {
            NSString *tmpDir = NSTemporaryDirectory();
            if (tmpDir == nil || tmpDir.length == 0) tmpDir = @"/tmp";
            NSString *fileName = [NSString stringWithFormat:@"txt_spool_%@.bin", [[NSUUID UUID] UUIDString]];
            NSString *joined = [tmpDir stringByAppendingPathComponent:fileName];
            spoolingPath = [joined UTF8String] ?: "";
        }

        // Shared create (same as Android): window, spool mode, path and threshold in one call;
        // a spool that is on opens its writer now (TEXT_SPOOL_* on failure).
        std::string bufferId;
        std::string err;
        std::shared_ptr<TxtLiveEntry> entry;
        if (txt_create_live(windowMaxChars, maxSegments, emitPartialEvents, partialEventMinIntervalMs,
                            spoolingModeRaw, spoolingPath, spoolingTemporary,
                            spoolingThresholdBytes, &bufferId, &err)) {
            entry = txt_get_live_entry(bufferId);
        }
        if (!entry) {
            txtRejectError(reject, err, "Failed to create live text buffer");
            return;
        }
        txtBindSegmentEvents(self, entry);
        resolve(txtLiveToDict(*entry));
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown createLiveTextBuffer error", nil);
    }
}

- (void)createLiveTextBufferFromOffline:(NSString *)offlineBufferId
                                 resolve:(RCTPromiseResolveBlock)resolve
                                  reject:(RCTPromiseRejectBlock)reject
{
    try {
        std::string offId = [offlineBufferId UTF8String] ?: "";
        NSString *tmpDir = NSTemporaryDirectory();
        if (tmpDir == nil || tmpDir.length == 0) tmpDir = @"/tmp";
        NSString *fileName = [NSString stringWithFormat:@"txt_spool_%@.bin", [[NSUUID UUID] UUIDString]];
        NSString *joined = [tmpDir stringByAppendingPathComponent:fileName];
        std::string spoolPath = [joined UTF8String] ?: "";

        std::string bufferId;
        std::string errCode;
        std::string errMsg;
        if (!txt_create_live_from_offline(offId, 65536, 4096, false, 0, "on", spoolPath, true,
                                          &bufferId, &errCode, &errMsg)) {
            // Carry the native code (TEXT_BUFFER_NOT_FOUND, TEXT_SPOOL_UNAVAILABLE, ...) through.
            NSString *code = errCode.empty() ? kTxtErrInternalError : SoNSString(errCode.c_str(), kTxtErrInternalError);
            NSString *msg = errMsg.empty()
                ? [NSString stringWithFormat:@"Failed to create live text buffer from %@", offlineBufferId]
                : ([NSString stringWithUTF8String:errMsg.c_str()] ?: @"Failed to create live text buffer");
            reject(code, msg, nil);
            return;
        }

        auto entry = txt_get_live_entry(bufferId);
        if (!entry) {
            reject(kTxtErrInternalError, @"Live text buffer missing after createLiveFromOffline", nil);
            return;
        }
        txtBindSegmentEvents(self, entry);
        resolve(txtLiveToDict(*entry));
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown createLiveTextBufferFromOffline error", nil);
    }
}

- (void)finalizeLiveTextBuffer:(NSString *)liveBufferId
                        resolve:(RCTPromiseResolveBlock)resolve
                         reject:(RCTPromiseRejectBlock)reject
{
    try {
        // Shared finalize (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED.
        std::string err;
        if (!txt_finalize_live([liveBufferId UTF8String] ?: "", &err)) {
            txtRejectError(reject, err, "Failed to finalize live text buffer");
            return;
        }
        resolve(nil);
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown finalizeLiveTextBuffer error", nil);
    }
}

- (void)getPipelineTextBufferInfo:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";

        if (auto offline = txt_get_offline_entry(bid)) {
            resolve(txtOfflineToDict(*offline));
            return;
        }
        if (auto live = txt_get_live_entry(bid)) {
            resolve(txtLiveToDict(*live));
            return;
        }
        reject(kTxtErrBufferNotFound,
               [NSString stringWithFormat:@"Text buffer not found: %@", bufferId], nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)releasePipelineTextBuffer:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    try {
        std::string bid = [bufferId UTF8String] ?: "";
        // Shared release (same as Android); an unknown id is not an error.
        txt_release_buffer(bid);
        {
            std::lock_guard<std::mutex> emitLock(g_txt_partial_emit_mutex);
            g_txt_partial_last_emit_ms.erase(bid);
        }
        resolve(nil);
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown releasePipelineTextBuffer error", nil);
    }
}

// ==================== Offline Getters ====================

- (void)getOfflineTextBufferTextSlice:(NSString *)bufferId
                            utf16Start:(double)utf16Start
                              maxUtf16:(double)maxUtf16
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        int s = (int)utf16Start;
        int m = (int)maxUtf16;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid,
                   [NSString stringWithFormat:@"Invalid slice args: start=%d, max=%d", s, m], nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge,
                   [NSString stringWithFormat:@"maxUtf16 %d exceeds max %d", m, kTxtMaxSliceCount], nil);
            return;
        }

        std::string slice;
        std::string err;
        if (!txt_copy_offline_text_utf16_slice(bid, s, m, &slice, &err)) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve([NSString stringWithUTF8String:slice.c_str()] ?: @"");
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferTokensSlice:(NSString *)bufferId
                                  start:(double)start
                               maxCount:(double)maxCount
                                resolve:(RCTPromiseResolveBlock)resolve
                                 reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &tokens = it->second->tokens;
        int total = (int)tokens.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:[NSString stringWithUTF8String:tokens[i].c_str()]];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferTimestampsSlice:(NSString *)bufferId
                                      start:(double)start
                                   maxCount:(double)maxCount
                                    resolve:(RCTPromiseResolveBlock)resolve
                                     reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &timestamps = it->second->timestamps;
        int total = (int)timestamps.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:@((double)timestamps[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferDurationsSlice:(NSString *)bufferId
                                     start:(double)start
                                  maxCount:(double)maxCount
                                   resolve:(RCTPromiseResolveBlock)resolve
                                    reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &durations = it->second->durations;
        int total = (int)durations.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:@((double)durations[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferSpatialSpansSlice:(NSString *)bufferId
                                        start:(double)start
                                     maxCount:(double)maxCount
                                      resolve:(RCTPromiseResolveBlock)resolve
                                       reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        int s = (int)start;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge, @"maxCount exceeds max", nil);
            return;
        }

        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }

        auto &spans = it->second->spatialSpans;
        int total = (int)spans.size();
        if (s >= total) {
            resolve([NSArray array]);
            return;
        }
        int end = MIN(s + m, total);
        NSMutableArray *arr = [NSMutableArray arrayWithCapacity:(end - s)];
        for (int i = s; i < end; i++) {
            [arr addObject:txtSpatialSpanToDict(spans[i])];
        }
        resolve(arr);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferLang:(NSString *)bufferId
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve([NSString stringWithUTF8String:it->second->lang.c_str()] ?: @"");
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferEmotion:(NSString *)bufferId
                             resolve:(RCTPromiseResolveBlock)resolve
                              reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve([NSString stringWithUTF8String:it->second->emotion.c_str()] ?: @"");
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)getOfflineTextBufferEvent:(NSString *)bufferId
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string bid = [bufferId UTF8String] ?: "";
        std::lock_guard<std::mutex> lock(g_txt_mutex);
        auto it = g_txt_offline.find(bid);
        if (it == g_txt_offline.end()) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Offline text buffer not found: %@", bufferId], nil);
            return;
        }
        resolve([NSString stringWithUTF8String:it->second->event.c_str()] ?: @"");
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

// ==================== Live Getters ====================

- (void)getLiveTextBufferPartialSlice:(NSString *)liveBufferId
                            utf16Start:(double)utf16Start
                              maxUtf16:(double)maxUtf16
                               resolve:(RCTPromiseResolveBlock)resolve
                                reject:(RCTPromiseRejectBlock)reject
{
    @try {
        std::string lid = [liveBufferId UTF8String] ?: "";
        int s = (int)utf16Start;
        int m = (int)maxUtf16;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }

        std::string slice;
        std::string err;
        if (!txt_copy_live_snapshot_utf16_slice(lid, s, m, &slice, &err)) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }
        resolve([NSString stringWithUTF8String:slice.c_str()] ?: @"");
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

- (void)setLiveTextBufferPartial:(NSString *)liveBufferId
                            text:(NSString *)text
                         resolve:(RCTPromiseResolveBlock)resolve
                          reject:(RCTPromiseRejectBlock)reject
{
    try {
    @try {
        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        if (!txt_write_partial([liveBufferId UTF8String] ?: "", [text UTF8String] ?: "", &err)) {
            txtRejectError(reject, err, "writePartial failed");
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
        return;
    }
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown setLiveTextBufferPartial error", nil);
    }
}

- (void)appendLiveTextBufferPartial:(NSString *)liveBufferId
                               text:(NSString *)text
                            resolve:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
    try {
    @try {
        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        if (!txt_append_text([liveBufferId UTF8String] ?: "", [text UTF8String] ?: "", &err)) {
            txtRejectError(reject, err, "appendText failed");
            return;
        }
        resolve(nil);
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
        return;
    }
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown appendLiveTextBufferPartial error", nil);
    }
}

- (void)appendLiveTextSegment:(NSString *)liveBufferId
                          text:(NSString *)text
                        tokens:(NSArray *)tokens
                  timestampsUs:(NSArray *)timestampsUs
                          meta:(NSDictionary *)meta
                       resolve:(RCTPromiseResolveBlock)resolve
                        reject:(RCTPromiseRejectBlock)reject
{
    try {
    @try {
        std::string lid = [liveBufferId UTF8String] ?: "";
        std::string textStr = [text UTF8String] ?: "";

        std::vector<std::string> tokenVec;
        if (tokens != nil) {
            tokenVec.reserve(tokens.count);
            for (id obj in tokens) {
                if ([obj isKindOfClass:[NSString class]]) {
                    tokenVec.emplace_back([(NSString *)obj UTF8String] ?: "");
                }
            }
        }

        std::vector<int64_t> timestampVec;
        if (timestampsUs != nil) {
            timestampVec.reserve(timestampsUs.count);
            for (id obj in timestampsUs) {
                if ([obj isKindOfClass:[NSNumber class]]) {
                    timestampVec.emplace_back((int64_t)llround([(NSNumber *)obj doubleValue]));
                }
            }
        }

        // Shared op (same as Android): TEXT_BUFFER_NOT_FOUND, TEXT_ALREADY_FINALIZED, TEXT_SPOOL_*.
        std::string err;
        const int segmentIndex = txt_commit_segment(lid, textStr, tokenVec, timestampVec, "append",
                                                    txtMetaJsonFromDict(meta), -1, &err);
        if (segmentIndex < 0) {
            txtRejectError(reject, err, "appendLiveTextSegment failed");
            return;
        }
        resolve(@{ @"segmentIndex": @(segmentIndex) });
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
        return;
    }
    } catch (const std::exception &e) {
        txtRejectWithStdException(reject, e);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown appendLiveTextSegment error", nil);
    }
}

- (void)getLiveTextBufferSegments:(NSString *)liveBufferId
                        startIndex:(double)startIndex
                          maxCount:(double)maxCount
                           options:(JS::NativeSherpaOnnx::SpecGetLiveTextBufferSegmentsOptions &)options
                           resolve:(RCTPromiseResolveBlock)resolve
                            reject:(RCTPromiseRejectBlock)reject
{
    try {
    @try {
        std::string lid = [liveBufferId UTF8String] ?: "";
        int s = (int)startIndex;
        int m = (int)maxCount;

        if (s < 0 || m <= 0) {
            reject(kTxtErrSliceInvalid, @"Invalid slice args", nil);
            return;
        }
        if (m > kTxtMaxSliceCount) {
            reject(kTxtErrSliceTooLarge,
                   [NSString stringWithFormat:@"maxCount %d exceeds max %d", m, kTxtMaxSliceCount], nil);
            return;
        }

        auto entry = txt_get_live_entry(lid);
        if (!entry) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }

        auto includeTokensOpt = options.includeTokens();
        BOOL includeTokens = includeTokensOpt.has_value() ? includeTokensOpt.value() : NO;
        auto includeTimestampsOpt = options.includeTimestamps();
        BOOL includeTimestamps = includeTimestampsOpt.has_value() ? includeTimestampsOpt.value() : NO;
        auto includeMetaOpt = options.includeMeta();
        BOOL includeMeta = includeMetaOpt.has_value() ? includeMetaOpt.value() : NO;

        auto segments = entry->getSegments(s, m);
        NSMutableArray *segmentArray = [NSMutableArray arrayWithCapacity:segments.size()];
        for (const auto &seg : segments) {
            NSMutableDictionary *segmentMap = [@{
                @"text": [NSString stringWithUTF8String:seg.text.c_str()] ?: @"",
                @"source": [NSString stringWithUTF8String:seg.source.c_str()] ?: @"unknown",
                @"segmentIndex": @(seg.segmentIndex),
            } mutableCopy];

            if (includeTokens) {
                NSMutableArray *tokenArr = [NSMutableArray arrayWithCapacity:seg.tokens.size()];
                for (const auto &tok : seg.tokens) {
                    [tokenArr addObject:[NSString stringWithUTF8String:tok.c_str()] ?: @""];
                }
                segmentMap[@"tokens"] = tokenArr;
            }

            if (includeTimestamps) {
                NSMutableArray *tsArr = [NSMutableArray arrayWithCapacity:seg.timestamps.size()];
                for (int64_t ts : seg.timestamps) {
                    [tsArr addObject:@((double)ts)];
                }
                segmentMap[@"timestampsUs"] = tsArr;
                if (seg.startTimeUs >= 0) {
                    segmentMap[@"startTimeUs"] = @((double)seg.startTimeUs);
                }
            }

            if (includeMeta && !seg.metaJson.empty()) {
                NSDictionary *metaDict = txtMetaDictFromJson(seg.metaJson);
                if (metaDict != nil) {
                    segmentMap[@"meta"] = metaDict;
                }
            }

            [segmentArray addObject:segmentMap];
        }

        resolve(@{ @"segments": segmentArray });
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
        return;
    }
    } catch (const std::exception &e) {
        reject(kTxtErrInternalError, [NSString stringWithUTF8String:e.what()], nil);
    } catch (...) {
        reject(kTxtErrInternalError, @"Unknown getLiveTextBufferSegments error", nil);
    }
}

- (void)getLiveTextBufferSegmentCount:(NSString *)liveBufferId
                              resolve:(RCTPromiseResolveBlock)resolve
                               reject:(RCTPromiseRejectBlock)reject
{
    @try {
        auto entry = txt_get_live_entry([liveBufferId UTF8String] ?: "");
        if (!entry) {
            reject(kTxtErrBufferNotFound,
                   [NSString stringWithFormat:@"Live text buffer not found: %@", liveBufferId], nil);
            return;
        }
        resolve(@(entry->segmentCount()));
    } @catch (NSException *exception) {
        reject(kTxtErrInternalError, exception.reason, nil);
    }
}

@end
