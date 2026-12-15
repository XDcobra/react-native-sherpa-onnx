#pragma once

#include "SoReject.h"
#include <exception>
#import "../lifecycle/SherpaOnnxModelLifecycleQueue.h"

// The registry guards cover load, quiesce and release. The bridge can also throw while
// converting options before dispatch, copying the block, resolving or building a result.
// Keep the code row and promise alive on both sides of the queue boundary.
struct SoLifecycleGuard {
  RCTPromiseRejectBlock reject;
  const sherpaonnx::SoModuleCodes &codes;
  enum Operation { Init, Destroy } operation;

  void enqueue(NSString *feature, dispatch_block_t block) const {
    const auto guard = *this;
    SherpaOnnxRunModelLifecycle(feature, ^{
      try {
        block();
      } catch (...) {
        guard.rejectException();
      }
    });
  }

  // Called from a catch handler on either side of dispatch.
  void rejectException(std::exception_ptr error = std::current_exception()) const noexcept {
    sherpaonnx::NativeRunFailure failure;
    const char *label = operation == Init ? "init" : "destroy";
    if (error) {
      sherpaonnx::GuardNativeRunReport(label, &failure, [&] { std::rethrow_exception(error); });
    } else {
      sherpaonnx::SetNativeFailure(&failure, false, label, nullptr);
    }
    const char *code = operation == Destroy ? codes.destroyError(failure.outOfMemory)
                                           : (failure.outOfMemory ? codes.outOfMemory : codes.initFailed);
    if (reject) {
      reject(SoLifecycleCode(code, operation == Init ? codes.initFailed : codes.destroyFailed),
             SoNSString(failure.message.c_str(), @"Native error"), nil);
    } else {
      NSLog(@"[SherpaOnnx] %s: %s (no reject block)", code, failure.message.c_str());
    }
  }
};
