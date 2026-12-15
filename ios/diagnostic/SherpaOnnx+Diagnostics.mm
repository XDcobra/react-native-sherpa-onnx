#import "SherpaOnnx.h"
#include "SoReject.h"

#include "../../android/src/main/cpp/jni/diagnostic/NativeDiagnostic.h"
#include "../../android/src/main/cpp/ort/OomInjection.h"

extern "C" {
const char* sherpa_diag_get_snapshot_json(void);
void sherpa_diag_set_enabled(int enabled);
void sherpa_diag_set_install_signal_handler(int install);
void sherpa_diag_init(int installSignalHandler);
}

@implementation SherpaOnnx (Diagnostics)

- (void)getNativeDiagnosticSnapshot:(RCTPromiseResolveBlock)resolve
                             reject:(RCTPromiseRejectBlock)reject
{
  @try {
    const char* json = sherpa_diag_get_snapshot_json();
    if (!json) {
      resolve(@"{\"enabled\":true,\"signalHandlerInstalled\":false,\"entries\":[]}");
      return;
    }
    resolve(SoNSString(json, @"{}"));
  } @catch (NSException* exception) {
    reject(@"DIAGNOSTICS_SNAPSHOT_FAILED", exception.reason, nil);
  }
}

- (void)configureNativeDiagnostics:(JS::NativeSherpaOnnx::SpecConfigureNativeDiagnosticsConfig &)config
                          resolve:(RCTPromiseResolveBlock)resolve
                           reject:(RCTPromiseRejectBlock)reject
{
  @try {
    auto enabledOpt = config.enabled();
    auto installHandlerOpt = config.installSignalHandler();
    const BOOL enabled = enabledOpt.has_value() ? enabledOpt.value() : YES;
    const BOOL installHandler =
        installHandlerOpt.has_value() ? installHandlerOpt.value() : YES;
    sherpa_diag_set_enabled(enabled ? 1 : 0);
    sherpa_diag_set_install_signal_handler(installHandler ? 1 : 0);
    sherpa_diag_init(installHandler ? 1 : 0);
    resolve(nil);
  } @catch (NSException* exception) {
    reject(@"DIAGNOSTICS_CONFIGURE_FAILED", exception.reason, nil);
  }
}

// Debug-only OOM injection switch (ort/OomInjection.h); a no-op resolving NO in release builds.
- (void)setDebugOomInjection:(NSString *)spec
                     resolve:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  @try {
    sherpaonnx::SetOomInjectionOverride(spec != nil ? spec.UTF8String : nullptr);
    resolve(@(sherpaonnx::IsOomInjectionAvailable()));
  } @catch (NSException* exception) {
    reject(@"DIAGNOSTICS_OOM_INJECTION_FAILED", exception.reason, nil);
  }
}

- (void)getDebugOomInjection:(RCTPromiseResolveBlock)resolve
                      reject:(RCTPromiseRejectBlock)reject
{
  @try {
    const std::string current = sherpaonnx::CurrentOomInjectionSpec();
    resolve([NSString stringWithUTF8String:current.c_str()]);
  } @catch (NSException* exception) {
    reject(@"DIAGNOSTICS_OOM_INJECTION_FAILED", exception.reason, nil);
  }
}

@end
