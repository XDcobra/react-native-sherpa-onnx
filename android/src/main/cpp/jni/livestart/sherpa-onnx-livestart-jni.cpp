/**
 * The one JNI entry of a pipeline start (com.sherpaonnx.livePipeline.LiveStartNative): checks
 * every buffer of the start through the shared buf_acquire_start and hands the opened cursors
 * to Kotlin, in a single crossing. A failure throws NativeCodedException(code, message) and
 * leaves no cursor behind.
 */
#include <jni.h>

#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"

#include "LiveStartWire.h"

#include <array>
#include <new>
#include <string>

namespace {

constexpr const char *kStartFailedCode = "PIPELINE_FAILED";

}  // namespace

extern "C" {

/**
 * @param codesId StartCodesId of the start's code table.
 * @param specs   one row of so_live_start::kSpecStride ints per buffer (LiveStartWire.h).
 * @param ids     the buffer ids, one per row.
 * @return one row of so_live_start::kResultStride ints per buffer (cursor id, audio sample
 *         rate); the cursors now belong to the caller. Null with an exception pending on failure.
 */
JNIEXPORT jintArray JNICALL
Java_com_sherpaonnx_livePipeline_LiveStartNative_nativeAcquire(JNIEnv *env, jclass,
                                                                jint codesId, jintArray specs,
                                                                jobjectArray ids) {
  try {
    if (specs == nullptr || ids == nullptr) {
      sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Invalid start spec: no specs or ids");
      return nullptr;
    }
    const jsize n = env->GetArrayLength(ids);
    const jsize packedLen = env->GetArrayLength(specs);
    if (n < 0 || static_cast<size_t>(n) > StartLease::kMaxSpecs) {
      sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Invalid start spec: too many buffers");
      return nullptr;
    }
    const size_t count = static_cast<size_t>(n);

    std::array<std::string, StartLease::kMaxSpecs> idStrings;
    for (size_t i = 0; i < count; ++i) {
      auto jid = static_cast<jstring>(env->GetObjectArrayElement(ids, static_cast<jsize>(i)));
      if (env->ExceptionCheck()) return nullptr;
      idStrings[i] = sherpaonnx::JStringToUtf8(env, jid);
      if (jid != nullptr) env->DeleteLocalRef(jid);
      if (env->ExceptionCheck()) return nullptr;
    }

    std::array<int32_t, StartLease::kMaxSpecs * so_live_start::kSpecStride> packed{};
    if (static_cast<size_t>(packedLen) > packed.size()) {
      sherpaonnx::JniThrowCoded(env, kStartFailedCode,
                                "Invalid start spec: packed length does not match the ids");
      return nullptr;
    }
    if (packedLen > 0) {
      env->GetIntArrayRegion(specs, 0, packedLen, reinterpret_cast<jint *>(packed.data()));
      if (env->ExceptionCheck()) return nullptr;
    }

    StartLease lease;
    std::array<int32_t, StartLease::kMaxSpecs * so_live_start::kResultStride> result{};
    const SoError err = so_live_start::Acquire(codesId, packed.data(),
                                               static_cast<size_t>(packedLen), idStrings.data(),
                                               count, &lease, result.data());
    if (so_throw_coded(env, err)) return nullptr;

    const jsize resultLen = static_cast<jsize>(count * so_live_start::kResultStride);
    jintArray out = env->NewIntArray(resultLen);
    if (out == nullptr) return nullptr;  // OutOfMemoryError pending; the lease drops the cursors
    env->SetIntArrayRegion(out, 0, resultLen, reinterpret_cast<const jint *>(result.data()));
    if (env->ExceptionCheck()) return nullptr;
    // Kotlin owns the cursors from here on.
    for (size_t i = 0; i < count; ++i) lease.claimCursor(i);
    return out;
  } catch (const std::bad_alloc &) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Not enough memory to check the buffers");
  } catch (const std::exception &e) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, e.what());
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Failed to check the buffers");
  }
  return nullptr;
}

}  // extern "C"
