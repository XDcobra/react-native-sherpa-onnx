/**
 * The one JNI entry of a pipeline start (com.sherpaonnx.livePipeline.LiveStartNative): checks
 * every buffer of the start through the shared buf_acquire_start and hands the opened cursors
 * to Kotlin, in a single crossing. A failure throws NativeCodedException(code, message) and
 * leaves no cursor behind.
 */
#include <jni.h>

#include "jni/audiobuffer/pinned_live.h"
#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"

#include "LiveOutputState.h"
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
 * @param specs   one row of so_live_start::kSpecStride longs per buffer (LiveStartWire.h).
 * @param ids     the buffer ids, one per row.
 * @return one row of so_live_start::kResultStride longs per buffer (cursor id, audio sample
 *         rate, kind, pin, start sample); the cursors and pins now belong to the caller. Null
 *         with an exception pending on failure.
 */
JNIEXPORT jlongArray JNICALL
Java_com_sherpaonnx_livePipeline_LiveStartNative_nativeAcquire(JNIEnv *env, jclass,
                                                                jint codesId, jlongArray specs,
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

    std::array<int64_t, StartLease::kMaxSpecs * so_live_start::kSpecStride> packed{};
    if (static_cast<size_t>(packedLen) > packed.size()) {
      sherpaonnx::JniThrowCoded(env, kStartFailedCode,
                                "Invalid start spec: packed length does not match the ids");
      return nullptr;
    }
    static_assert(sizeof(jlong) == sizeof(int64_t), "jlong is 64 bits");
    if (packedLen > 0) {
      env->GetLongArrayRegion(specs, 0, packedLen, reinterpret_cast<jlong *>(packed.data()));
      if (env->ExceptionCheck()) return nullptr;
    }

    StartLease lease;
    std::array<int64_t, StartLease::kMaxSpecs * so_live_start::kResultStride> result{};
    const SoError err = so_live_start::Acquire(
        codesId, packed.data(), static_cast<size_t>(packedLen), idStrings.data(), count, &lease,
        result.data(), &so_pin_live, &so_unpin_live);
    if (so_throw_coded(env, err)) return nullptr;

    // Until Kotlin holds the result the pins are ours: a failure below frees them (the lease
    // drops the cursors).
    auto dropPins = [&]() {
      for (size_t i = 0; i < count; ++i) {
        const int64_t pin = result[i * so_live_start::kResultStride + so_live_start::kResPin];
        if (pin != 0) so_unpin_live(pin);
      }
    };
    const jsize resultLen = static_cast<jsize>(count * so_live_start::kResultStride);
    jlongArray out = env->NewLongArray(resultLen);
    if (out == nullptr) {  // OutOfMemoryError pending
      dropPins();
      return nullptr;
    }
    env->SetLongArrayRegion(out, 0, resultLen, reinterpret_cast<const jlong *>(result.data()));
    if (env->ExceptionCheck()) {
      dropPins();
      return nullptr;
    }
    // Kotlin owns the cursors and pins from here on.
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

/**
 * The look after a refused write into a pipeline's live output (LiveOutputState.h
 * so_live_output_look): throws NativeCodedException with the module's code and the buffer (role
 * `output`) when the output went away (released, or a moved audio buffer); otherwise returns
 * whether the output is finalized (the pipeline ends normally) or still records (false).
 * @param kind LiveBufKind of the output (live audio 0, live text 2, live segment 4).
 */
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_livePipeline_LiveStartNative_nativeOutputLook(JNIEnv *env, jclass,
                                                                   jint codesId, jint kind,
                                                                   jstring bufferId) {
  try {
    const StartCodes *codes = so_start_codes_for(static_cast<int>(codesId));
    if (codes == nullptr) {
      sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Invalid start code table");
      return JNI_FALSE;
    }
    SoInputKind outputKind = SoInputKind::Audio;
    if (kind == 2) {
      outputKind = SoInputKind::Text;
    } else if (kind == 4) {
      outputKind = SoInputKind::Segment;
    } else if (kind != 0) {
      return JNI_FALSE;  // not a live output kind
    }
    const std::string id = sherpaonnx::JStringToUtf8(env, bufferId);
    if (env->ExceptionCheck()) return JNI_FALSE;
    bool finished = false;
    if (so_throw_coded(env, so_live_output_look(*codes, outputKind, id, &finished))) {
      return JNI_FALSE;
    }
    return finished ? JNI_TRUE : JNI_FALSE;
  } catch (const std::bad_alloc &) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Not enough memory to look at the output");
  } catch (const std::exception &e) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, e.what());
  } catch (...) {
    sherpaonnx::JniThrowCoded(env, kStartFailedCode, "Failed to look at the output");
  }
  return JNI_FALSE;
}

}  // extern "C"
