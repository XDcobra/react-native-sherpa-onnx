/**
 * sherpa-onnx-archive-jni.cpp
 *
 * JNI bindings for ArchiveHelper: nativeExtract, nativeExtractFromStream, nativeBeginOperation,
 * nativeEndOperation, nativeCancelOperation, nativeComputeFileSha256, nativeProbeArchive, and the
 * no-follow delete nativeRemoveFileTree.
 */
#include <jni.h>
#include "jni/jni_coded.h"
#include "jni/jni_utf8.h"
#include <string>
#include <algorithm>
#include "archive/sherpa-onnx-archive-extractor.h"
#include "archive/sherpa-onnx-archive-remove-tree.h"
#include <android/log.h>

static JavaVM* g_vm = nullptr;

extern "C" JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM* vm, void*) {
  g_vm = vm;
  JNIEnv* env = nullptr;
  if (vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) != JNI_OK) {
    return -1;
  }
  // Cache the coded exception class here, on a thread with the app class loader. A missing
  // class must not fail the load: the first throw tries again and reports the lookup error.
  if (!sherpaonnx::JniCodedInit(env) && env->ExceptionCheck()) env->ExceptionClear();
  return JNI_VERSION_1_6;
}

// ── Helpers ──────────────────────────────────────────────────────

namespace {

/** Build a WritableMap from ExtractionResult and resolve the promise. */
static void ResolveWithExtractionResult(
    JNIEnv* env, jobject j_promise, const ExtractionResult& result, const std::string& target_path) {
  jclass promise_class = env->GetObjectClass(j_promise);
  jmethodID resolve_method = env->GetMethodID(promise_class, "resolve", "(Ljava/lang/Object;)V");

  jclass arguments_class = env->FindClass("com/facebook/react/bridge/Arguments");
  jmethodID create_map = env->GetStaticMethodID(arguments_class, "createMap",
                                                  "()Lcom/facebook/react/bridge/WritableMap;");
  jobject map = env->CallStaticObjectMethod(arguments_class, create_map);

  jclass map_class = env->FindClass("com/facebook/react/bridge/WritableMap");
  jmethodID putBoolean = env->GetMethodID(map_class, "putBoolean", "(Ljava/lang/String;Z)V");
  jmethodID putString = env->GetMethodID(map_class, "putString",
                                          "(Ljava/lang/String;Ljava/lang/String;)V");
  jmethodID putInt = env->GetMethodID(map_class, "putInt", "(Ljava/lang/String;I)V");
  jmethodID putDouble = env->GetMethodID(map_class, "putDouble", "(Ljava/lang/String;D)V");

  env->CallVoidMethod(map, putBoolean, env->NewStringUTF("success"),
                       result.success ? JNI_TRUE : JNI_FALSE);
  env->CallVoidMethod(map, putBoolean, env->NewStringUTF("paused"),
                       result.paused ? JNI_TRUE : JNI_FALSE);
  env->CallVoidMethod(map, putInt, env->NewStringUTF("lastEntryIndex"),
                       result.last_entry_index);
  env->CallVoidMethod(map, putDouble, env->NewStringUTF("bytesExtracted"),
                       static_cast<double>(result.bytes_extracted));

  env->CallVoidMethod(map, putString, env->NewStringUTF("lastEntryPath"),
                       sherpaonnx::NewJStringUtf8(env, result.last_entry_path));

  if (result.success) {
    env->CallVoidMethod(map, putString, env->NewStringUTF("path"),
                         sherpaonnx::NewJStringUtf8(env, target_path));
    if (!result.sha256.empty()) {
      env->CallVoidMethod(map, putString, env->NewStringUTF("sha256"),
                           sherpaonnx::NewJStringUtf8(env, result.sha256));
    }
  } else if (!result.paused) {
    __android_log_print(ANDROID_LOG_WARN, "SherpaOnnxNative",
                         "[DOWNLOAD_INTERNAL_ERROR] %s", result.error.c_str());
    env->CallVoidMethod(map, putString, env->NewStringUTF("reason"),
                         sherpaonnx::NewJStringUtf8(env, result.error));
  }

  env->CallVoidMethod(j_promise, resolve_method, map);

  env->DeleteLocalRef(map);
  env->DeleteLocalRef(promise_class);
  env->DeleteLocalRef(arguments_class);
  env->DeleteLocalRef(map_class);
}

/** Create a progress callback that forwards to a Java lambda via JNI. */
static ArchiveHelper::ProgressCallback MakeProgressCallback(
    jobject j_callback_global, jmethodID method) {
  if (!j_callback_global || !method) return nullptr;

  return [j_callback_global, method](
      long long bytes, long long total, double percent, int entry_index) {
    JNIEnv* env = nullptr;
    bool should_detach = false;

    if (g_vm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_EDETACHED) {
      if (g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK) {
        should_detach = true;
      } else {
        return;
      }
    }

    if (env) {
      env->CallVoidMethod(
          j_callback_global,
          method,
          static_cast<jlong>(bytes),
          static_cast<jlong>(total),
          static_cast<jdouble>(percent),
          static_cast<jint>(entry_index));
      if (env->ExceptionCheck()) env->ExceptionClear();
      if (should_detach) g_vm->DetachCurrentThread();
    }
  };
}

// ── Stream read context ─────────────────────────────────────────

struct InputStreamReadContext {
  JNIEnv* env = nullptr;
  jobject stream_global = nullptr;
  jmethodID read_method = nullptr;
  jbyteArray byte_array = nullptr;
  const size_t buffer_size = 64 * 1024;
};

static std::ptrdiff_t JniStreamRead(void* buf, size_t len, void* user_data) {
  auto* ctx = static_cast<InputStreamReadContext*>(user_data);
  if (!ctx || !ctx->env || !ctx->stream_global || !ctx->read_method || !ctx->byte_array) {
    return -1;
  }
  jint to_read = static_cast<jint>(std::min(static_cast<size_t>(len), static_cast<size_t>(ctx->buffer_size)));
  jint n = ctx->env->CallIntMethod(ctx->stream_global, ctx->read_method,
                                    ctx->byte_array, static_cast<jint>(0), to_read);
  if (ctx->env->ExceptionCheck()) {
    ctx->env->ExceptionClear();
    return -1;
  }
  if (n <= 0) return 0;
  ctx->env->GetByteArrayRegion(ctx->byte_array, 0, n, static_cast<jbyte*>(buf));
  return static_cast<std::ptrdiff_t>(n);
}

}  // namespace

// ── JNI: nativeExtract ──────────────────────────────────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeExtract(
    JNIEnv* env,
    jobject,
    jstring j_source_path,
    jstring j_target_path,
    jboolean j_force,
    jint j_skip_entries,
    jstring j_operation_id,
    jobject j_progress_callback,
    jboolean j_skip_integrity_probe,
    jobject j_promise) {

  const std::string source_str = sherpaonnx::JStringToUtf8(env, j_source_path);
  const std::string target_str = sherpaonnx::JStringToUtf8(env, j_target_path);
  const std::string operation_id = sherpaonnx::JStringToUtf8(env, j_operation_id);

  // Progress callback
  jmethodID progress_method = nullptr;
  jobject callback_global = nullptr;
  if (j_progress_callback) {
    jclass cb_class = env->GetObjectClass(j_progress_callback);
    progress_method = env->GetMethodID(cb_class, "invoke", "(JJDI)V");
    if (env->ExceptionCheck()) {
      // No usable callback: extract without progress.
      env->ExceptionClear();
      progress_method = nullptr;
    }
    env->DeleteLocalRef(cb_class);
    callback_global = progress_method != nullptr ? env->NewGlobalRef(j_progress_callback) : nullptr;
  }

  auto on_progress = MakeProgressCallback(callback_global, progress_method);

  ExtractionResult result = ArchiveHelper::Extract(
      source_str, target_str, j_force == JNI_TRUE,
      static_cast<int>(j_skip_entries), on_progress, operation_id,
      j_skip_integrity_probe == JNI_TRUE);

  ResolveWithExtractionResult(env, j_promise, result, target_str);

  if (callback_global) env->DeleteGlobalRef(callback_global);
}

// ── JNI: nativeExtractFromStream ────────────────────────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeExtractFromStream(
    JNIEnv* env,
    jobject,
    jobject j_input_stream,
    jstring j_target_path,
    jboolean j_force,
    jint j_skip_entries,
    jstring j_operation_id,
    jobject j_progress_callback,
    jobject j_promise) {

  const std::string target_str = sherpaonnx::JStringToUtf8(env, j_target_path);
  const std::string operation_id = sherpaonnx::JStringToUtf8(env, j_operation_id);

  // Setup stream read context
  jobject stream_global = env->NewGlobalRef(j_input_stream);
  jclass stream_class = env->GetObjectClass(j_input_stream);
  jmethodID read_method = env->GetMethodID(stream_class, "read", "([BII)I");
  // A failed lookup leaves a pending exception: clear it before any further JNI call.
  if (env->ExceptionCheck()) {
    env->ExceptionClear();
    read_method = nullptr;
  }
  env->DeleteLocalRef(stream_class);

  // An early return below never reaches ArchiveHelper::ExtractFromStream, which is what ends the
  // registration of BeginOperation (FinishOperation): end it here, and settle the promise.
  auto reject_before_extract = [&](const char* message) {
    ArchiveHelper::EndOperation(operation_id);
    // The failure that brought us here may have left an exception pending (a missing method, an
    // OutOfMemoryError): clear it, every call below needs a clean env.
    if (env->ExceptionCheck()) env->ExceptionClear();
    jclass promise_class = env->GetObjectClass(j_promise);
    jmethodID reject = promise_class != nullptr
                           ? env->GetMethodID(promise_class, "reject",
                                              "(Ljava/lang/String;Ljava/lang/String;)V")
                           : nullptr;
    jstring code = env->NewStringUTF("DOWNLOAD_INTERNAL_ERROR");
    jstring text = env->NewStringUTF(message);
    if (reject != nullptr && code != nullptr && text != nullptr) {
      env->CallVoidMethod(j_promise, reject, code, text);
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
    if (code != nullptr) env->DeleteLocalRef(code);
    if (text != nullptr) env->DeleteLocalRef(text);
    if (promise_class != nullptr) env->DeleteLocalRef(promise_class);
  };

  if (!read_method) {
    env->DeleteGlobalRef(stream_global);
    reject_before_extract("InputStream.read([B)I not found");
    return;
  }

  jbyteArray byte_array = env->NewByteArray(static_cast<jsize>(64 * 1024));
  if (!byte_array) {
    env->DeleteGlobalRef(stream_global);
    reject_before_extract("could not allocate the stream read buffer");
    return;
  }

  InputStreamReadContext read_ctx;
  read_ctx.env = env;
  read_ctx.stream_global = stream_global;
  read_ctx.read_method = read_method;
  read_ctx.byte_array = byte_array;

  // Progress callback
  jmethodID progress_method = nullptr;
  jobject callback_global = nullptr;
  if (j_progress_callback) {
    jclass cb_class = env->GetObjectClass(j_progress_callback);
    progress_method = env->GetMethodID(cb_class, "invoke", "(JJDI)V");
    if (env->ExceptionCheck()) {
      // No usable callback: extract without progress.
      env->ExceptionClear();
      progress_method = nullptr;
    }
    env->DeleteLocalRef(cb_class);
    callback_global = progress_method != nullptr ? env->NewGlobalRef(j_progress_callback) : nullptr;
  }

  auto on_progress = MakeProgressCallback(callback_global, progress_method);

  ExtractionResult result = ArchiveHelper::ExtractFromStream(
      &JniStreamRead, &read_ctx, target_str, j_force == JNI_TRUE,
      static_cast<int>(j_skip_entries), on_progress, operation_id);

  ResolveWithExtractionResult(env, j_promise, result, target_str);

  env->DeleteGlobalRef(stream_global);
  env->DeleteLocalRef(byte_array);
  if (callback_global) env->DeleteGlobalRef(callback_global);
}

// ── JNI: nativeBeginOperation / nativeEndOperation ──────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeBeginOperation(
    JNIEnv* env, jobject, jstring j_operation_id) {
  ArchiveHelper::BeginOperation(sherpaonnx::JStringToUtf8(env, j_operation_id));
}

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeEndOperation(
    JNIEnv* env, jobject, jstring j_operation_id) {
  ArchiveHelper::EndOperation(sherpaonnx::JStringToUtf8(env, j_operation_id));
}

// ── JNI: nativeRemoveFileTree ───────────────────────────────────

/** Removes a file, link or tree without following links; throws NativeCodedException on failure. */
extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeRemoveFileTree(
    JNIEnv* env, jobject, jstring j_path) {
  const RemoveTreeResult result = RemoveTreeNoFollow(sherpaonnx::JStringToUtf8(env, j_path));
  if (!result.ok) sherpaonnx::JniThrowCoded(env, result.code.c_str(), result.message);
}

// ── JNI: nativeCancelOperation ──────────────────────────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeCancelOperation(
    JNIEnv* env, jobject, jstring j_operation_id) {
  ArchiveHelper::CancelOperation(sherpaonnx::JStringToUtf8(env, j_operation_id));
}

// ── JNI: nativeComputeFileSha256 ────────────────────────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeComputeFileSha256(
    JNIEnv* env, jobject, jstring j_file_path, jobject j_promise) {
  const std::string file_str = sherpaonnx::JStringToUtf8(env, j_file_path);

  jclass promise_class = env->GetObjectClass(j_promise);
  jmethodID resolve = env->GetMethodID(promise_class, "resolve", "(Ljava/lang/Object;)V");
  jmethodID reject = env->GetMethodID(promise_class, "reject",
                                        "(Ljava/lang/String;Ljava/lang/String;)V");

  std::string error_msg, sha256;
  bool success = ArchiveHelper::ComputeFileSha256(file_str, &error_msg, &sha256);

  if (success) {
    env->CallVoidMethod(j_promise, resolve, sherpaonnx::NewJStringUtf8(env, sha256));
  } else {
    __android_log_print(ANDROID_LOG_WARN, "SherpaOnnxNative",
                         "[DOWNLOAD_CHECKSUM_FAILED] %s", error_msg.c_str());
    env->CallVoidMethod(j_promise, reject,
                         env->NewStringUTF("DOWNLOAD_CHECKSUM_FAILED"),
                         sherpaonnx::NewJStringUtf8(env, error_msg));
  }

  env->DeleteLocalRef(promise_class);
}

// ── JNI: nativeProbeArchive ─────────────────────────────────────

extern "C" JNIEXPORT void JNICALL
Java_com_sherpaonnx_archive_facade_SherpaOnnxArchiveHelper_nativeProbeArchive(
    JNIEnv* env,
    jobject,
    jstring j_source_path,
    jdouble j_expected_bytes,
    jobject j_promise) {
  const std::string source_str = sherpaonnx::JStringToUtf8(env, j_source_path);

  // NaN / negative → skip expected-bytes check (-1).
  long long expected = -1;
  if (j_expected_bytes == j_expected_bytes && j_expected_bytes > 0) {
    expected = static_cast<long long>(j_expected_bytes);
  }

  ArchiveProbeResult probe = ArchiveHelper::Probe(source_str, expected);

  jclass promise_class = env->GetObjectClass(j_promise);
  jmethodID resolve = env->GetMethodID(promise_class, "resolve", "(Ljava/lang/Object;)V");

  jclass arguments_class = env->FindClass("com/facebook/react/bridge/Arguments");
  jmethodID create_map = env->GetStaticMethodID(
      arguments_class, "createMap", "()Lcom/facebook/react/bridge/WritableMap;");
  jobject map = env->CallStaticObjectMethod(arguments_class, create_map);

  jclass map_class = env->FindClass("com/facebook/react/bridge/WritableMap");
  jmethodID putBoolean =
      env->GetMethodID(map_class, "putBoolean", "(Ljava/lang/String;Z)V");
  jmethodID putString =
      env->GetMethodID(map_class, "putString", "(Ljava/lang/String;Ljava/lang/String;)V");
  jmethodID putDouble =
      env->GetMethodID(map_class, "putDouble", "(Ljava/lang/String;D)V");

  env->CallVoidMethod(map, putBoolean, env->NewStringUTF("ok"),
                      probe.ok ? JNI_TRUE : JNI_FALSE);
  env->CallVoidMethod(map, putDouble, env->NewStringUTF("fileSize"),
                      static_cast<jdouble>(probe.file_size));
  if (!probe.format.empty()) {
    env->CallVoidMethod(map, putString, env->NewStringUTF("format"),
                        sherpaonnx::NewJStringUtf8(env, probe.format));
  }
  if (!probe.ok) {
    if (!probe.error_code.empty()) {
      env->CallVoidMethod(map, putString, env->NewStringUTF("code"),
                          sherpaonnx::NewJStringUtf8(env, probe.error_code));
    }
    if (!probe.error.empty()) {
      env->CallVoidMethod(map, putString, env->NewStringUTF("message"),
                          sherpaonnx::NewJStringUtf8(env, probe.error));
    }
  }

  env->CallVoidMethod(j_promise, resolve, map);
  env->DeleteLocalRef(promise_class);
}
