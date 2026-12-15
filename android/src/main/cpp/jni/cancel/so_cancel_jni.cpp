/**
 * JNI of the one native cancel registry (common/SoCancel.h), used by the Kotlin object
 * com.sherpaonnx.cancel.NativeCancel. A lease handle is a heap Lease (id + token): the flag stays
 * valid until nativeRelease, whatever happens to the registry entry meanwhile.
 */
#include <jni.h>

#include <string>

#include "SoCancel.h"
#include "jni/jni_utf8.h"

using sherpaonnx::cancel::Early;
using sherpaonnx::cancel::Group;

extern "C" {

JNIEXPORT jlong JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeAcquire(
    JNIEnv* env, jclass, jstring operationId, jboolean honourEarlyCancel, jint group) {
  return static_cast<jlong>(sherpaonnx::cancel::AcquireLease(
      sherpaonnx::JStringToUtf8(env, operationId),
      honourEarlyCancel ? Early::kHonour : Early::kIgnore, static_cast<Group>(group)));
}

JNIEXPORT void JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeRelease(JNIEnv*, jclass,
                                                                             jlong handle) {
  sherpaonnx::cancel::ReleaseLease(static_cast<int64_t>(handle));
}

JNIEXPORT jlong JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeFlagAddress(JNIEnv*, jclass,
                                                                                  jlong handle) {
  return static_cast<jlong>(
      reinterpret_cast<intptr_t>(sherpaonnx::cancel::LeaseFlag(static_cast<int64_t>(handle))));
}

JNIEXPORT jboolean JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeIsCancelled(JNIEnv*, jclass,
                                                                                     jlong handle) {
  const auto* lease = reinterpret_cast<const sherpaonnx::cancel::Lease*>(static_cast<int64_t>(handle));
  return lease != nullptr && lease->IsCancelled();
}

JNIEXPORT jboolean JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeIsOperationCancelled(
    JNIEnv* env, jclass, jstring operationId) {
  return sherpaonnx::cancel::IsCancelled(sherpaonnx::JStringToUtf8(env, operationId));
}

JNIEXPORT void JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeCancel(JNIEnv* env, jclass,
                                                                            jstring operationId) {
  sherpaonnx::cancel::Cancel(sherpaonnx::JStringToUtf8(env, operationId));
}

JNIEXPORT void JNICALL Java_com_sherpaonnx_cancel_NativeCancel_nativeCancelGroup(JNIEnv*, jclass,
                                                                                 jint group) {
  sherpaonnx::cancel::CancelGroup(static_cast<Group>(group));
}

}  // extern "C"
