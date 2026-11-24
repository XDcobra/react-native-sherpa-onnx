#ifdef __ANDROID__

#include "platform/android/SurfaceTextureBridge.h"

#include <android/native_window_jni.h>
#include <android/surface_texture.h>
#include <android/surface_texture_jni.h>
#include <pthread.h>

#include <mutex>

#include "VideoLog.h"

namespace sherpa_onnx {
namespace video {

namespace {

JavaVM* gVm = nullptr;
jclass gClass = nullptr;
jmethodID gCtor = nullptr;
jmethodID gSurface = nullptr;
jmethodID gSurfaceTexture = nullptr;
jmethodID gAwait = nullptr;
jmethodID gPending = nullptr;
jmethodID gUpdate = nullptr;
jmethodID gTransform = nullptr;
jmethodID gRelease = nullptr;
std::mutex gMu;

pthread_key_t gDetachKey;
pthread_once_t gDetachOnce = PTHREAD_ONCE_INIT;

void DetachThread(void*) {
  if (gVm != nullptr) gVm->DetachCurrentThread();
}

/** The calling thread's JNIEnv; a native thread attaches once and detaches at its exit. */
JNIEnv* Env() {
  if (gVm == nullptr) return nullptr;
  JNIEnv* env = nullptr;
  if (gVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) {
    return env;
  }
  if (gVm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  pthread_once(&gDetachOnce, [] { pthread_key_create(&gDetachKey, DetachThread); });
  pthread_setspecific(gDetachKey, reinterpret_cast<void*>(1));
  return env;
}

bool ClearException(JNIEnv* env, const char* what) {
  if (!env->ExceptionCheck()) return false;
  env->ExceptionDescribe();
  env->ExceptionClear();
  VIDEO_LOGW("video.gpu st %s threw", what);
  return true;
}

}  // namespace

bool InitSurfaceTextureBridge(JNIEnv* env) {
  std::lock_guard<std::mutex> lock(gMu);
  if (gClass != nullptr) return true;
  if (env == nullptr || env->GetJavaVM(&gVm) != JNI_OK) return false;
  jclass c = env->FindClass("com/sherpaonnx/video/gpu/DecoderSurfaceTexture");
  if (c == nullptr) {
    ClearException(env, "FindClass");
    return false;
  }
  gClass = static_cast<jclass>(env->NewGlobalRef(c));
  env->DeleteLocalRef(c);
  gCtor = env->GetMethodID(gClass, "<init>", "(I)V");
  gSurface = env->GetMethodID(gClass, "surface", "()Landroid/view/Surface;");
  gSurfaceTexture =
      env->GetMethodID(gClass, "surfaceTexture", "()Landroid/graphics/SurfaceTexture;");
  gAwait = env->GetMethodID(gClass, "awaitFrame", "(J)Z");
  gPending = env->GetMethodID(gClass, "pending", "()J");
  gUpdate = env->GetMethodID(gClass, "update", "()J");
  gTransform = env->GetMethodID(gClass, "transform", "()[F");
  gRelease = env->GetMethodID(gClass, "release", "()V");
  const bool ok = gCtor && gSurface && gSurfaceTexture && gAwait && gPending && gUpdate &&
                  gTransform && gRelease;
  if (!ok) {
    ClearException(env, "GetMethodID");
    env->DeleteGlobalRef(gClass);
    gClass = nullptr;
  }
  return ok;
}

bool SurfaceTextureBridgeReady() {
  std::lock_guard<std::mutex> lock(gMu);
  return gClass != nullptr;
}

const char* LatchPathName(LatchPath path) { return path == LatchPath::Ndk ? "ndk" : "java"; }

Result<std::unique_ptr<SurfaceTextureSink>> SurfaceTextureSink::Create(GLuint oesTexture) {
  Result<std::unique_ptr<SurfaceTextureSink>> r;
  JNIEnv* env = Env();
  if (env == nullptr || !SurfaceTextureBridgeReady()) {
    r.status = Status::Fail(kErrGpuUnavailable, "SurfaceTexture bridge not initialised");
    return r;
  }
  std::unique_ptr<SurfaceTextureSink> s(new SurfaceTextureSink());
  jobject obj = env->NewObject(gClass, gCtor, static_cast<jint>(oesTexture));
  if (obj == nullptr || ClearException(env, "create")) {
    r.status = Status::Fail(kErrGpuUnavailable, "SurfaceTexture");
    return r;
  }
  s->object_ = env->NewGlobalRef(obj);
  env->DeleteLocalRef(obj);
  jobject surface = env->CallObjectMethod(s->object_, gSurface);
  if (surface == nullptr || ClearException(env, "surface")) {
    r.status = Status::Fail(kErrGpuUnavailable, "SurfaceTexture surface");
    return r;
  }
  s->window_ = ANativeWindow_fromSurface(env, surface);
  env->DeleteLocalRef(surface);
  jobject st = env->CallObjectMethod(s->object_, gSurfaceTexture);
  if (st != nullptr && !ClearException(env, "surfaceTexture")) {
    s->texture_ = env->NewGlobalRef(st);
    env->DeleteLocalRef(st);
  }
  if (__builtin_available(android 28, *)) {
    if (s->texture_ != nullptr) {
      s->ndk_ = ASurfaceTexture_fromSurfaceTexture(env, s->texture_);
    }
  }
  if (s->window_ == nullptr) {
    r.status = Status::Fail(kErrGpuUnavailable, "SurfaceTexture window");
    return r;
  }
  r.value = std::move(s);
  return r;
}

SurfaceTextureSink::~SurfaceTextureSink() {
  if (__builtin_available(android 28, *)) {
    if (ndk_ != nullptr) ASurfaceTexture_release(static_cast<ASurfaceTexture*>(ndk_));
  }
  ndk_ = nullptr;
  if (window_ != nullptr) {
    ANativeWindow_release(window_);
    window_ = nullptr;
  }
  JNIEnv* env = Env();
  if (env == nullptr) return;
  if (object_ != nullptr) {
    env->CallVoidMethod(object_, gRelease);
    ClearException(env, "release");
    env->DeleteGlobalRef(object_);
  }
  if (texture_ != nullptr) env->DeleteGlobalRef(texture_);
}

void SurfaceTextureSink::SetLatchPath(LatchPath path) {
  path_ = path == LatchPath::Ndk && ndk_ != nullptr ? LatchPath::Ndk : LatchPath::Java;
}

int64_t SurfaceTextureSink::Pending() {
  JNIEnv* env = Env();
  if (env == nullptr) return 0;
  const jlong n = env->CallLongMethod(object_, gPending);
  return ClearException(env, "pending") ? 0 : static_cast<int64_t>(n);
}

Status SurfaceTextureSink::Latch(int64_t timeoutUs, int64_t* timestampNs, float transform[16]) {
  JNIEnv* env = Env();
  if (env == nullptr) return Status::Fail(kErrGpuUnavailable, "no JNIEnv");
  const jlong ms = timeoutUs <= 0 ? 0 : (timeoutUs + 999) / 1000;
  const jboolean got = env->CallBooleanMethod(object_, gAwait, ms);
  if (ClearException(env, "await")) return Status::Fail(kErrDecodeFailed, "SurfaceTexture wait");
  if (!got) return Status::Fail(kErrTryAgain, "no frame from the decoder");
  if (path_ == LatchPath::Ndk) {
    if (__builtin_available(android 28, *)) {
      auto* st = static_cast<ASurfaceTexture*>(ndk_);
      if (ASurfaceTexture_updateTexImage(st) != 0) {
        return Status::Fail(kErrDecodeFailed, "updateTexImage");
      }
      *timestampNs = ASurfaceTexture_getTimestamp(st);
      ASurfaceTexture_getTransformMatrix(st, transform);
      return Status::Ok();
    }
  }
  const jlong ts = env->CallLongMethod(object_, gUpdate);
  if (ClearException(env, "update")) return Status::Fail(kErrDecodeFailed, "updateTexImage");
  *timestampNs = static_cast<int64_t>(ts);
  auto arr = static_cast<jfloatArray>(env->CallObjectMethod(object_, gTransform));
  if (arr == nullptr || ClearException(env, "transform")) {
    return Status::Fail(kErrDecodeFailed, "transform");
  }
  env->GetFloatArrayRegion(arr, 0, 16, transform);
  env->DeleteLocalRef(arr);
  return Status::Ok();
}

}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
