#ifdef __ANDROID__

#include "platform/android/LayerMediaAndroid.h"

#include "jni/jni_utf8.h"
#include <android/bitmap.h>
#include <pthread.h>

#include <cstring>
#include <map>
#include <mutex>
#include <string>
#include <tuple>

#include "VideoLog.h"
#include "compose/DecoderBudget.h"
#include "compose/ImageDecode.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

namespace {

JavaVM* gVm = nullptr;
jclass gClass = nullptr;
jmethodID gDecode = nullptr;
jmethodID gName = nullptr;
jmethodID gCapacity = nullptr;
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
  if (gVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) == JNI_OK) return env;
  if (gVm->AttachCurrentThread(&env, nullptr) != JNI_OK) return nullptr;
  pthread_once(&gDetachOnce, [] { pthread_key_create(&gDetachKey, DetachThread); });
  pthread_setspecific(gDetachKey, reinterpret_cast<void*>(1));
  return env;
}

std::string TakeException(JNIEnv* env) {
  if (!env->ExceptionCheck()) return "";
  jthrowable t = env->ExceptionOccurred();
  env->ExceptionClear();
  std::string msg = "exception";
  jclass c = env->GetObjectClass(t);
  jmethodID m = env->GetMethodID(c, "toString", "()Ljava/lang/String;");
  if (m != nullptr) {
    auto s = static_cast<jstring>(env->CallObjectMethod(t, m));
    if (s != nullptr && !env->ExceptionCheck()) {
      const char* u = env->GetStringUTFChars(s, nullptr);
      msg = u;
      env->ReleaseStringUTFChars(s, u);
      env->DeleteLocalRef(s);
    }
    env->ExceptionClear();
  }
  env->DeleteLocalRef(c);
  env->DeleteLocalRef(t);
  return msg;
}

Status DecodeAndroid(const std::string& path, int maxSide, DecodedImage* out) {
  JNIEnv* env = Env();
  if (env == nullptr || gClass == nullptr) {
    return Status::Fail(kErrDecoderUnavailable, "image decoder bridge unavailable");
  }
  jstring jpath = sherpaonnx::NewJStringUtf8(env, path);
  jobject bmp = env->CallStaticObjectMethod(gClass, gDecode, jpath, static_cast<jint>(maxSide));
  env->DeleteLocalRef(jpath);
  const std::string err = TakeException(env);
  if (!err.empty() || bmp == nullptr) {
    if (bmp != nullptr) env->DeleteLocalRef(bmp);
    return Status::Fail(kErrInvalidArgument,
                        "image " + path + ": cannot decode" + (err.empty() ? "" : " (" + err + ")"));
  }
  AndroidBitmapInfo info;
  void* pixels = nullptr;
  Status st = Status::Ok();
  if (AndroidBitmap_getInfo(env, bmp, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
      info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) {
    st = Status::Fail(kErrInvalidArgument, "image " + path + ": not an RGBA_8888 bitmap");
  } else if (AndroidBitmap_lockPixels(env, bmp, &pixels) != ANDROID_BITMAP_RESULT_SUCCESS ||
             pixels == nullptr) {
    st = Status::Fail(kErrInvalidArgument, "image " + path + ": cannot lock the pixels");
  } else {
    // ARGB_8888 is R, G, B, A in memory, premultiplied (the bitmap default).
    out->width = static_cast<int>(info.width);
    out->height = static_cast<int>(info.height);
    out->rgba.resize(static_cast<size_t>(info.width) * info.height * 4);
    const auto* src = static_cast<const uint8_t*>(pixels);
    const size_t row = static_cast<size_t>(info.width) * 4;
    for (uint32_t y = 0; y < info.height; ++y) {
      std::memcpy(out->rgba.data() + y * row, src + static_cast<size_t>(y) * info.stride, row);
    }
    const bool premultiplied = (info.flags & ANDROID_BITMAP_FLAGS_ALPHA_MASK) ==
                               ANDROID_BITMAP_FLAGS_ALPHA_PREMUL;
    if (!premultiplied && (info.flags & ANDROID_BITMAP_FLAGS_ALPHA_MASK) !=
                              ANDROID_BITMAP_FLAGS_ALPHA_OPAQUE) {
      for (size_t i = 0; i < out->rgba.size(); i += 4) {
        const int a = out->rgba[i + 3];
        for (int c = 0; c < 3; ++c) {
          out->rgba[i + c] = static_cast<uint8_t>((out->rgba[i + c] * a + 127) / 255);
        }
      }
    }
    AndroidBitmap_unlockPixels(env, bmp);
    auto name = static_cast<jstring>(env->CallStaticObjectMethod(gClass, gName));
    if (name != nullptr && !env->ExceptionCheck()) {
      const char* u = env->GetStringUTFChars(name, nullptr);
      out->decoder = u;
      env->ReleaseStringUTFChars(name, u);
      env->DeleteLocalRef(name);
    }
    TakeException(env);
  }
  // The pixels are copied: the bitmap goes back now, not with the next GC.
  jclass bc = env->GetObjectClass(bmp);
  jmethodID recycle = env->GetMethodID(bc, "recycle", "()V");
  if (recycle != nullptr) env->CallVoidMethod(bmp, recycle);
  TakeException(env);
  env->DeleteLocalRef(bc);
  env->DeleteLocalRef(bmp);
  return st;
}

const char* MimeOf(const std::string& codec) {
  if (codec == "hevc") return "video/hevc";
  if (codec == "vp9") return "video/x-vnd.on2.vp9";
  if (codec == "av1") return "video/av01";
  return "video/avc";
}

HardwareDecodeCapacity QueryAndroid(const DecodeStream& s) {
  static std::mutex cacheMu;
  static std::map<std::tuple<std::string, int, int>, HardwareDecodeCapacity> cache;
  const auto key = std::make_tuple(s.codec, s.width, s.height);
  {
    std::lock_guard<std::mutex> lock(cacheMu);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second;
  }
  HardwareDecodeCapacity c;
  JNIEnv* env = Env();
  if (env == nullptr || gClass == nullptr || gCapacity == nullptr) return c;
  jstring mime = env->NewStringUTF(MimeOf(s.codec));
  auto arr = static_cast<jdoubleArray>(env->CallStaticObjectMethod(
      gClass, gCapacity, mime, static_cast<jint>(s.width), static_cast<jint>(s.height),
      static_cast<jdouble>(s.fps)));
  env->DeleteLocalRef(mime);
  if (!TakeException(env).empty() || arr == nullptr) return c;
  jdouble v[4] = {0, 0, 0, 0};
  if (env->GetArrayLength(arr) >= 4) env->GetDoubleArrayRegion(arr, 0, 4, v);
  env->DeleteLocalRef(arr);
  c.present = v[0] > 0.5;
  c.instances = static_cast<int>(v[1]);
  c.fps = v[2];
  c.source = v[3] < 0.5 ? "measured" : v[3] < 1.5 ? "performance-point" : "declared";
  VIDEO_LOGI("video.budget hw %s %dx%d present=%d instances=%d fps=%.1f (%s)", s.codec.c_str(),
             s.width, s.height, c.present ? 1 : 0, c.instances, c.fps, c.source.c_str());
  std::lock_guard<std::mutex> lock(cacheMu);
  cache[key] = c;
  return c;
}

}  // namespace

bool InitLayerMediaBridge(JNIEnv* env, int64_t totalRamBytes) {
  DecoderBudget::Instance().SetDevice(totalRamBytes, 0);
  std::lock_guard<std::mutex> lock(gMu);
  if (gClass == nullptr) {
    if (env == nullptr || env->GetJavaVM(&gVm) != JNI_OK) return false;
    jclass c = env->FindClass("com/sherpaonnx/video/image/LayerMedia");
    if (c == nullptr) {
      TakeException(env);
      return false;
    }
    gClass = static_cast<jclass>(env->NewGlobalRef(c));
    env->DeleteLocalRef(c);
    gDecode = env->GetStaticMethodID(gClass, "decodeImage",
                                     "(Ljava/lang/String;I)Landroid/graphics/Bitmap;");
    gName = env->GetStaticMethodID(gClass, "imageDecoderName", "()Ljava/lang/String;");
    gCapacity = env->GetStaticMethodID(gClass, "decodeCapacity", "(Ljava/lang/String;IID)[D");
    if (!TakeException(env).empty() || gDecode == nullptr || gName == nullptr ||
        gCapacity == nullptr) {
      env->DeleteGlobalRef(gClass);
      gClass = nullptr;
      return false;
    }
  }
  RegisterImageDecoder(DecodeAndroid);
  DecoderBudget::Instance().SetHardwareCapacity(QueryAndroid);
  return true;
}

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
