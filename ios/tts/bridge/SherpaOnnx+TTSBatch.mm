/**
 * SherpaOnnx+TTSBatch.mm — Buffer-to-buffer offline TTS synthesis.
 */

#import "../../SherpaOnnx.h"
#import <React/RCTLog.h>

#include "engine/TtsEngineStore.h"
#include "options/TtsGenerationOptionsHelpers.h"
#include "SoOptionMap.h"
#include "sherpa-onnx-tts-engine-wrapper.h"
#include "sherpa-onnx-tts-generate-error.h"
#include "sherpa-onnx-tts-generation-options.h"
#include "AudioRegistry.h"
#include "OfflineRunCodes.h"
#include "SoCancel.h"
#include "SoRunTracker.h"
#include "SoReject.h"
#include "TextRegistry.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>
#import "../../provider/SherpaProviderErrors.h"
#include "SoObjC.h"

namespace {

std::string TtsOperationIdFromOptions(NSDictionary *options) {
    id raw = options != nil ? options[@"operationId"] : nil;
    if (![raw isKindOfClass:[NSString class]]) return "";
    NSString *trimmed = [(NSString *)raw stringByTrimmingCharactersInSet:
                         [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    return trimmed.length > 0 ? std::string([trimmed UTF8String]) : "";
}

}  // namespace

@implementation SherpaOnnx (TTSBatch)

static NSString *const kOfflineOomCode = @"TTS_OUT_OF_MEMORY";
static NSString *const kTtsCancelledCode = @"TTS_CANCELLED";
static NSString *const kOfflineTtsOomMessage =
    @"Not enough memory for offline text-to-speech. Please use a streaming mode for large inputs. "
    @"Alternatively, use the segmentation engine to process smaller segments with offline models "
    @"(see docs/segmentation-engine.md).";

/** Rejects with the reason the shared wrapper gave for a result without audio. */
static void RejectTtsGenerateError(RCTPromiseRejectBlock reject,
                                   const sherpaonnx::TtsWrapper::AudioResult &audio,
                                   const std::string &executionProvider) {
    if (audio.errorCode == sherpaonnx::kTtsErrorOom) {
        NSLog(@"synthesizeTts native OOM: %s", audio.errorMessage.c_str());
        reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
        return;
    }
    NSString *message = audio.errorMessage.empty()
        ? nil
        : [NSString stringWithUTF8String:audio.errorMessage.c_str()];
    SherpaRejectRun(reject, @"TTS_GENERATE_FAILED", audio.errorCode,
                    message ?: @"TTS generated empty audio", executionProvider);
}

/**
 * Batch synthesis runs here, not on the module's method queue, so other SDK calls
 * (buffers, unload, player) are not blocked while a model generates. Serial: one
 * batch synthesis at a time, as before.
 */
static dispatch_queue_t TtsSynthesisQueue() {
    static dispatch_queue_t queue;
    static dispatch_once_t once;
    dispatch_once(&once, ^{
        dispatch_queue_attr_t attr = dispatch_queue_attr_make_with_qos_class(
            DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0);
        queue = dispatch_queue_create("com.sherpaonnx.tts.synthesis", attr);
    });
    return queue;
}

- (void)so_synthesizeTts:(NSString *)instanceId
         textInBufferId:(NSString *)textInBufferId
        audioOutBufferId:(NSString *)audioOutBufferId
                 options:(NSDictionary *)options
                 resolve:(RCTPromiseResolveBlock)resolve
                  reject:(RCTPromiseRejectBlock)reject
{
    // Registered here, on the module queue, so a later cancelTtsSynthesis call always finds it.
    std::string operationId = TtsOperationIdFromOptions(options);
    std::shared_ptr<sherpaonnx::cancel::ScopedCancel> cancelScope;
    if (!operationId.empty()) {
        cancelScope = std::make_shared<sherpaonnx::cancel::ScopedCancel>(
            operationId, sherpaonnx::cancel::Early::kIgnore);
    }
    // A run with an operationId also registers with the instance (before it leases the engine): a
    // destroy / re-init quiesce stops it and it rejects TTS_CANCELLED (template v2.5). A run
    // without an operationId has no cancel hook and finishes on its lease.
    std::shared_ptr<sherpaonnx::so_run::RunGuard> runGuard;
    if (!operationId.empty()) {
        runGuard = std::make_shared<sherpaonnx::so_run::RunGuard>(sherpaonnx::TtsRuns(), InstanceIdOf(instanceId));
    }
    dispatch_async(TtsSynthesisQueue(), ^{
        [self so_synthesizeTtsNow:instanceId
                   textInBufferId:textInBufferId
                  audioOutBufferId:audioOutBufferId
                           options:options
                       cancelScope:cancelScope
                          runGuard:runGuard
                           resolve:resolve
                            reject:reject];
    });
}

/**
 * Stops the synthesizeTts call started with this operationId: the model stops at its
 * next chunk (the progress callback returns 0) and that call rejects with TTS_CANCELLED
 * instead of keeping partial audio. Unknown ids are ignored.
 */
- (void)cancelTtsSynthesis:(NSString *)operationId
                   resolve:(RCTPromiseResolveBlock)resolve
                    reject:(RCTPromiseRejectBlock)reject
{
    NSString *trimmed = [operationId ?: @"" stringByTrimmingCharactersInSet:
                         [NSCharacterSet whitespaceAndNewlineCharacterSet]];
    if (trimmed.length > 0) {
        sherpaonnx::cancel::Cancel(std::string([trimmed UTF8String]));
    }
    resolve(nil);
}

- (void)so_synthesizeTtsNow:(NSString *)instanceId
             textInBufferId:(NSString *)textInBufferId
            audioOutBufferId:(NSString *)audioOutBufferId
                     options:(NSDictionary *)options
                  cancelScope:(std::shared_ptr<sherpaonnx::cancel::ScopedCancel>)cancelScope
                     runGuard:(std::shared_ptr<sherpaonnx::so_run::RunGuard>)runGuard
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
    auto isCancelled = [cancelScope, runGuard]() {
        return (cancelScope != nullptr && cancelScope->IsCancelled()) ||
               (runGuard != nullptr && runGuard->IsStopped());
    };
    if (isCancelled()) {
        reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
        return;
    }
    if (textInBufferId == nil || [textInBufferId length] == 0) {
        reject(@"TTS_BUFFER_NOT_FOUND", @"textInBufferId is required", nil);
        return;
    }
    if (audioOutBufferId == nil || [audioOutBufferId length] == 0) {
        reject(@"TTS_BUFFER_NOT_FOUND", @"audioOutBufferId is required", nil);
        return;
    }

    std::string textInIdStr = [textInBufferId UTF8String];
    std::string audioOutIdStr = [audioOutBufferId UTF8String];

    // 1. Resolve the TTS engine: one lease for the whole run (a re-init or destroy of the id waits
    // for it, or answers busy), so the engine is never released under the synthesis.
    TtsLease engine = AcquireTtsOrReject(InstanceIdOf(instanceId), reject);
    if (!engine) return;
    sherpaonnx::TtsWrapper *wrapper = engine.get();

    // 2. Resolve input text buffer
    if (textInIdStr.find("txt_off_") != 0) {
        reject(@"TTS_BUFFER_KIND_MISMATCH",
               [NSString stringWithFormat:@"Expected offline text buffer (txt_off_*), got: %@", textInBufferId], nil);
        return;
    }
    std::string text;
    {
        TxtOfflineTextView textView;
        std::string viewCode;
        std::string viewMsg;
        if (!txt_acquire_offline_text_view(textInIdStr, /*allowEmpty=*/true, &textView, &viewCode,
                                           &viewMsg)) {
            NSString *msg = [NSString stringWithUTF8String:viewMsg.c_str()] ?: @"Text buffer read failed";
            reject(@"TTS_BUFFER_NOT_FOUND", msg, nil);
            return;
        }
        if (textView.bytes == 0 || textView.data == nullptr) {
            if (!NSDictionaryHasPhonemeInput(options)) {
                reject(@"TTS_BUFFER_EMPTY",
                       [NSString stringWithFormat:@"Text buffer is empty or not populated: %@", textInBufferId],
                       nil);
                return;
            }
            text.clear();
        } else {
            text.assign(textView.data, textView.bytes);
        }
    }

    // 3. Resolve output audio buffer (the shared check: an empty in-memory offline buffer)
    if (SoRejectIfFailed(so_check_offline_audio_out(so_offline_run::kTts, audioOutIdStr, true), reject)) {
        return;
    }
    int audioOutSampleRate = 0;
    int audioOutNumSamples = 0;
    std::string paErrCode;
    std::string paErrMsg;
    if (!pa_get_offline_metadata(audioOutIdStr, &audioOutSampleRate, &audioOutNumSamples, &paErrCode, &paErrMsg)) {
        reject(@"TTS_BUFFER_NOT_FOUND",
               [NSString stringWithFormat:@"Offline audio buffer not found: %@", audioOutBufferId], nil);
        return;
    }

    // 4. Sample rate strict check
    int32_t modelSampleRate = wrapper->getSampleRate();
    if (modelSampleRate > 0 && audioOutSampleRate != modelSampleRate) {
        reject(@"TTS_SAMPLE_RATE_MISMATCH",
               [NSString stringWithFormat:@"audioOut.sampleRate (%d) != model sampleRate (%d). Allocate with getTtsSampleRate() or tts.getSampleRate().",
                audioOutSampleRate, modelSampleRate], nil);
        return;
    }

    @try {
        // 5. Resolve the generation options with the shared parser: the same defaults, ranges,
        // silenceScale / lang / extra rules and model type policy as every other platform path.
        sherpaonnx::OptionMap scalarMap;
        sherpaonnx::OptionMap extraMap;
        std::string mapError;
        if (!TtsGenerationMapsFromDictionary(options, &scalarMap, &extraMap, &mapError)) {
            reject([NSString stringWithUTF8String:sherpaonnx::kTtsCodes.invalidArgument],
                   [NSString stringWithUTF8String:mapError.c_str()], nil);
            return;
        }
        sherpaonnx::TtsGenerationOptions generation;
        const sherpaonnx::TtsGenerationError resolveError = sherpaonnx::ResolveTtsGenerationOptions(
            scalarMap, extraMap, wrapper->getModelKind(), sherpaonnx::TtsGenerationMode::kBatch, &generation);
        if (resolveError.failed()) {
            reject([NSString stringWithUTF8String:resolveError.code.c_str()],
                   [NSString stringWithUTF8String:resolveError.message.c_str()], nil);
            return;
        }
        if (options != nil) {
            generation.phonemeCodepoints = PhonemeCodepointsFromId(options[@"phonemeCodepoints"]);
            generation.tokens = TokensFromId(options[@"tokens"]);
        }
        const double sid = generation.sid;
        const double speed = generation.speed;

        // 6. Voice cloning: the reference audio is an input of the run (kind, existence, not
        // empty: shared), kept alive by its keepalive for the whole generate.
        std::optional<sherpaonnx::VoiceCloneOptions> cloneOpt =
            sherpaonnx::MakeTtsVoiceCloneOptions(generation, wrapper->config().silenceScale);
        if (generation.hasVoiceClone()) {
            PaOfflineSampleView refView;
            if (SoRejectIfFailed(
                    so_acquire_offline_input(so_offline_run::kTts, generation.referenceAudioBufferId, -1, -1,
                                             &refView),
                    reject)) {
                return;
            }
            cloneOpt->reference_pcm = refView.data;
            cloneOpt->reference_pcm_count = static_cast<int32_t>(refView.count);
            cloneOpt->reference_sample_rate = refView.sampleRate;
            cloneOpt->reference_keepalive = refView.entry;
        }

        NSString *operationId = nil;
        if (options != nil) {
            id opRaw = options[@"operationId"];
            if ([opRaw isKindOfClass:[NSString class]]) {
                NSString *trimmed = [(NSString *)opRaw stringByTrimmingCharactersInSet:
                                     [NSCharacterSet whitespaceAndNewlineCharacterSet]];
                if ([trimmed length] > 0) {
                    operationId = trimmed;
                }
            }
        }

        sherpaonnx::TtsWrapper::AudioResult result;
        result.sampleRate = 0;
        if (operationId != nil) {
            std::vector<float> collected;
            collected.reserve(16000);
            __weak SherpaOnnx *weakSelf = self;
            NSString *opIdCopy = [operationId copy];
            auto streamCb = [&collected, weakSelf, opIdCopy, isCancelled](
                                const float *chunk, int32_t n, float progress) -> int32_t {
                if (chunk != nullptr && n > 0) {
                    collected.insert(collected.end(), chunk, chunk + n);
                }
                float clamped = progress;
                if (clamped < 0.f) clamped = 0.f;
                if (clamped > 1.f) clamped = 1.f;
                dispatch_async(dispatch_get_main_queue(), ^{
                    SherpaOnnx *emitter = weakSelf;
                    if (!emitter) {
                        return;
                    }
                    [emitter sendEventWithName:@"ttsGenerateProgress"
                                          body:@{
                                              @"operationId": opIdCopy,
                                              @"progress": @(clamped),
                                          }];
                });
                // 0 tells the model to stop after this chunk.
                return isCancelled() ? 0 : 1;
            };
            // The chunks drive progress; the result is the model's complete audio, which
            // keeps the pauses between sentences and silence scaling the chunks lack.
            sherpaonnx::TtsWrapper::AudioResult finalAudio;
            finalAudio.sampleRate = 0;
            bool ok = false;
            if (cloneOpt.has_value()) {
                ok = wrapper->generateStream(
                    text,
                    static_cast<int32_t>(sid),
                    static_cast<float>(speed),
                    streamCb,
                    cloneOpt,
                    &finalAudio);
            } else {
                ok = wrapper->generateStream(
                    text,
                    static_cast<int32_t>(sid),
                    static_cast<float>(speed),
                    streamCb,
                    &finalAudio);
            }
            if (ok && !finalAudio.samples.empty() && finalAudio.sampleRate > 0) {
                result = std::move(finalAudio);
            } else {
                if (isCancelled()) {
                    reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
                    return;
                }
                if (!ok || collected.empty()) {
                    RejectTtsGenerateError(reject, finalAudio, wrapper->executionProvider());
                    return;
                }
                result.samples = std::move(collected);
                result.sampleRate = wrapper->getSampleRate();
            }
        } else {
            result = wrapper->generate(
                text,
                static_cast<int32_t>(sid),
                static_cast<float>(speed),
                cloneOpt
            );
        }

        // A cancelled run may still return the chunks made before it stopped: drop them.
        if (isCancelled()) {
            reject(kTtsCancelledCode, @"TTS synthesis was cancelled", nil);
            return;
        }
        if (result.samples.empty() || result.sampleRate == 0) {
            RejectTtsGenerateError(reject, result, wrapper->executionProvider());
            return;
        }

        // 7. Adopt samples into the output buffer (move)
        {
            std::string adoptErrCode;
            std::string adoptErrMsg;
            if (!pa_adopt_offline_samples_if_empty(audioOutIdStr, std::move(result.samples), &adoptErrCode, &adoptErrMsg)) {
                reject(@"TTS_AUDIO_OUT_ALREADY_POPULATED",
                       [NSString stringWithFormat:@"Audio output buffer was populated concurrently: %@", audioOutBufferId], nil);
                return;
            }
        }

        // Upgrade to mmap if it exceeds the threshold
        pa_upgradeToMmapIfNeeded(audioOutIdStr);

        resolve([NSNull null]);
    } @catch (NSException *exception) {
        NSString *reason = exception.reason ?: @"";
        NSString *reasonLower = [reason lowercaseString];
        if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
            reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
            return;
        }
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS synthesis: %@", exception.reason];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_GENERATE_FAILED", errorMsg, nil);
    } @catch (...) {
        NSString *reason = @"unexpected native error";
        NSString *reasonLower = [reason lowercaseString];
        if ([reasonLower containsString:@"memory"] || [reasonLower containsString:@"alloc"]) {
            reject(kOfflineOomCode, kOfflineTtsOomMessage, nil);
            return;
        }
        NSString *errorMsg = [NSString stringWithFormat:@"Exception during TTS synthesis: %@", @"unexpected native error"];
        NSLog(@"%@", errorMsg);
        reject(@"TTS_GENERATE_FAILED", errorMsg, nil);
    }
}

@end
