#include "ImageResultJsValue.h"
#include "jni/jni_result.h"
#include "jni/jni_utf8.h"
#include "ImageRegistry.h"
#include "decode/ImageDecoder.h"
#include "platform/android/AImageDecoderBackend.h"

#include <android/bitmap.h>
#include <android/log.h>
#include <jni.h>

#include <cstring>
#include <string>
#include <vector>

#define TAG "SherpaOnnx:image"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)

namespace {

using namespace sherpa_onnx::image;
using sherpaonnx::JniResult;

jobject ImageFailure(JNIEnv* env, const std::string& code, const std::string& message) {
  return JniResult(env, [&] {
    auto out = so::Value::MakeMap();
    out.Set("ok", so::Value::Bool(false));
    out.Set("errorCode", so::Value::String(code));
    out.Set("errorMessage", so::Value::String(message));
    return out;
  });
}

jobject ImageInfoResult(JNIEnv* env, const ImageBufferInfo& info) {
  return JniResult(env, [&] { return BuildImageBufferInfoJsValue(info); });
}

JavaVM* gJvm = nullptr;
jclass gHeicClass = nullptr;
jmethodID gHeicMethod = nullptr;

void InstallAndroidHeicHook(JNIEnv* env) {
  env->GetJavaVM(&gJvm);
  jclass cls = env->FindClass("com/sherpaonnx/image/ImageBufferService");
  if (!cls) {
    LOGI("HEIC hook: ImageBufferService class not found");
    return;
  }
  if (gHeicClass) env->DeleteGlobalRef(gHeicClass);
  gHeicClass = static_cast<jclass>(env->NewGlobalRef(cls));
  env->DeleteLocalRef(cls);
  gHeicMethod = env->GetStaticMethodID(
      gHeicClass, "decodeHeicToRgbNative", "([BI)Ljava/util/HashMap;");
  if (!gHeicMethod) {
    LOGI("HEIC hook: decodeHeicToRgbNative not found");
    return;
  }
  sherpa_onnx::image::ImageDecoder::SetPlatformHeicDecoder(
      [](const uint8_t* data, size_t size,
         const sherpa_onnx::image::DecodeOptions& opts)
          -> sherpa_onnx::image::DecodeResult {
        sherpa_onnx::image::DecodeResult fail;
        fail.ok = false;
        fail.errorCode = "IMAGE_FORMAT_UNSUPPORTED";
        fail.errorMessage = "HEIC JNI decode failed";
        fail.format = sherpa_onnx::image::DecodeFormat::Heic;
        if (!gJvm || !gHeicClass || !gHeicMethod || !data || size == 0) {
          return fail;
        }
        JNIEnv* env = nullptr;
        bool attached = false;
        if (gJvm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6) !=
            JNI_OK) {
          if (gJvm->AttachCurrentThread(&env, nullptr) != JNI_OK || !env) {
            return fail;
          }
          attached = true;
        }
        jbyteArray arr = env->NewByteArray(static_cast<jsize>(size));
        if (!arr) {
          if (attached) gJvm->DetachCurrentThread();
          return fail;
        }
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(size),
                                reinterpret_cast<const jbyte*>(data));
        jobject map = env->CallStaticObjectMethod(gHeicClass, gHeicMethod, arr,
                                                  static_cast<jint>(opts.maxSide));
        env->DeleteLocalRef(arr);
        if (!map || env->ExceptionCheck()) {
          if (env->ExceptionCheck()) env->ExceptionClear();
          if (attached) gJvm->DetachCurrentThread();
          return fail;
        }
        jclass mapClass = env->GetObjectClass(map);
        jmethodID get = env->GetMethodID(
            mapClass, "get", "(Ljava/lang/Object;)Ljava/lang/Object;");
        auto getObj = [&](const char* key) -> jobject {
          jstring jkey = env->NewStringUTF(key);
          jobject v = env->CallObjectMethod(map, get, jkey);
          env->DeleteLocalRef(jkey);
          return v;
        };
        jobject okObj = getObj("ok");
        jclass boolClass = env->FindClass("java/lang/Boolean");
        jmethodID boolValue = env->GetMethodID(boolClass, "booleanValue", "()Z");
        const bool ok =
            okObj && boolValue && env->CallBooleanMethod(okObj, boolValue);
        env->DeleteLocalRef(boolClass);
        if (okObj) env->DeleteLocalRef(okObj);
        if (!ok) {
          env->DeleteLocalRef(mapClass);
          env->DeleteLocalRef(map);
          if (attached) gJvm->DetachCurrentThread();
          return fail;
        }
        jobject wObj = getObj("width");
        jobject hObj = getObj("height");
        jobject rgbObj = getObj("rgb");
        jclass intClass = env->FindClass("java/lang/Integer");
        jmethodID intValue = env->GetMethodID(intClass, "intValue", "()I");
        const int width = wObj && intValue ? env->CallIntMethod(wObj, intValue) : 0;
        const int height = hObj && intValue ? env->CallIntMethod(hObj, intValue) : 0;
        env->DeleteLocalRef(intClass);
        if (wObj) env->DeleteLocalRef(wObj);
        if (hObj) env->DeleteLocalRef(hObj);
        auto* rgbArr = reinterpret_cast<jbyteArray>(rgbObj);
        sherpa_onnx::image::DecodeResult okRes;
        if (width > 0 && height > 0 && rgbArr) {
          const size_t need =
              static_cast<size_t>(width) * static_cast<size_t>(height) * 3u;
          const jsize len = env->GetArrayLength(rgbArr);
          if (static_cast<size_t>(len) >= need) {
            jbyte* rgb = env->GetByteArrayElements(rgbArr, nullptr);
            if (rgb) {
              okRes.ok = true;
              okRes.format = sherpa_onnx::image::DecodeFormat::Heic;
              okRes.frame.width = width;
              okRes.frame.height = height;
              okRes.frame.rgb.assign(reinterpret_cast<uint8_t*>(rgb),
                                     reinterpret_cast<uint8_t*>(rgb) + need);
              env->ReleaseByteArrayElements(rgbArr, rgb, JNI_ABORT);
            }
          }
        }
        if (rgbObj) env->DeleteLocalRef(rgbObj);
        env->DeleteLocalRef(mapClass);
        env->DeleteLocalRef(map);
        if (attached) gJvm->DetachCurrentThread();
        return okRes.ok ? okRes : fail;
      });
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeInit(
    JNIEnv* env, jclass, jstring cacheDir, jlong totalRamBytes) {
  auto& reg = sherpa_onnx::image::ImageRegistry::Instance();
  reg.SetCacheDir(sherpaonnx::JStringToUtf8(env, cacheDir));
  reg.ConfigureThreshold(sherpa_onnx::image::ImageThresholdPlatform::Android,
                         static_cast<uint64_t>(totalRamBytes));
  const int n = reg.SweepOrphanedTempFiles();
  InstallAndroidHeicHook(env);
  LOGI("ImageBuffer init cacheDir set, orphanSweep deleted=%d", n);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeCreateFromFiles(
    JNIEnv* env, jclass, jobjectArray jPaths, jint maxSide, jint hotFrames,
    jstring jDecodePolicy) {
  if (!jPaths) return ImageFailure(env, "IMAGE_INVALID_ARGUMENT", "paths required");
  const jsize n = env->GetArrayLength(jPaths);
  std::vector<std::string> paths;
  paths.reserve(static_cast<size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    auto jstr = static_cast<jstring>(env->GetObjectArrayElement(jPaths, i));
    paths.push_back(sherpaonnx::JStringToUtf8(env, jstr));
    if (jstr) env->DeleteLocalRef(jstr);
  }
  sherpa_onnx::image::DecodeOptions opts;
  opts.maxSide = maxSide;
  opts.hotFrames = hotFrames;
  opts.decodePolicy = sherpaonnx::JStringToUtf8(env, jDecodePolicy);
  auto result =
      sherpa_onnx::image::ImageRegistry::Instance().CreateFromFiles(paths, opts);
  if (!result.ok) return ImageFailure(env, result.errorCode, result.errorMessage);
  return ImageInfoResult(env, result.info);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeCreateFromBytesList(
    JNIEnv* env, jclass, jobjectArray jBlobs, jint maxSide, jint hotFrames,
    jboolean fileOrigin, jstring jDecodePolicy) {
  if (!jBlobs) return ImageFailure(env, "IMAGE_INVALID_ARGUMENT", "blobs required");
  const jsize n = env->GetArrayLength(jBlobs);
  std::vector<std::vector<uint8_t>> blobs;
  blobs.reserve(static_cast<size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    auto arr = static_cast<jbyteArray>(env->GetObjectArrayElement(jBlobs, i));
    if (!arr) {
      blobs.emplace_back();
      continue;
    }
    const jsize len = env->GetArrayLength(arr);
    jbyte* bytes = env->GetByteArrayElements(arr, nullptr);
    std::vector<uint8_t> blob(static_cast<size_t>(len));
    if (bytes && len > 0) {
      std::memcpy(blob.data(), bytes, static_cast<size_t>(len));
      env->ReleaseByteArrayElements(arr, bytes, JNI_ABORT);
    }
    blobs.push_back(std::move(blob));
    env->DeleteLocalRef(arr);
  }
  sherpa_onnx::image::DecodeOptions opts;
  opts.maxSide = maxSide;
  opts.hotFrames = hotFrames;
  opts.decodePolicy = sherpaonnx::JStringToUtf8(env, jDecodePolicy);
  const auto pathType =
      fileOrigin ? sherpa_onnx::image::ImageThresholdPathType::FileOrigin
                 : sherpa_onnx::image::ImageThresholdPathType::HeapOrigin;
  auto result = sherpa_onnx::image::ImageRegistry::Instance().CreateFromBytesList(
      blobs, opts, pathType);
  if (!result.ok) return ImageFailure(env, result.errorCode, result.errorMessage);
  return ImageInfoResult(env, result.info);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeCreateEmpty(JNIEnv* env,
                                                              jclass) {
  const std::string id =
      sherpa_onnx::image::ImageRegistry::Instance().CreateEmpty();
  return sherpaonnx::NewJStringUtf8(env, id);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeGetInfo(JNIEnv* env, jclass,
                                                          jstring jBufferId) {
  sherpa_onnx::image::ImageBufferInfo info;
  if (!sherpa_onnx::image::ImageRegistry::Instance().GetInfo(
          sherpaonnx::JStringToUtf8(env, jBufferId), info)) {
    return nullptr;
  }
  return ImageInfoResult(env, info);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeGetFrameInfo(
    JNIEnv* env, jclass, jstring jBufferId, jint frameIndex) {
  sherpa_onnx::image::ImageFrameInfo info;
  if (!sherpa_onnx::image::ImageRegistry::Instance().GetFrameInfo(
          sherpaonnx::JStringToUtf8(env, jBufferId), frameIndex, info)) {
    return nullptr;
  }
  return JniResult(env, [&] { return BuildImageFrameInfoJsValue(info); });
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeRelease(JNIEnv* env, jclass,
                                                          jstring jBufferId) {
  return sherpa_onnx::image::ImageRegistry::Instance().Release(
             sherpaonnx::JStringToUtf8(env, jBufferId))
             ? JNI_TRUE
             : JNI_FALSE;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeProbe(
    JNIEnv* env, jclass, jbyteArray jBytes) {
  if (!jBytes) return ImageFailure(env, "IMAGE_DECODE_FAILED", "empty image bytes");
  const jsize len = env->GetArrayLength(jBytes);
  jbyte* bytes = env->GetByteArrayElements(jBytes, nullptr);
  if (!bytes || len <= 0) {
    if (bytes) {
      env->ReleaseByteArrayElements(jBytes, bytes, JNI_ABORT);
    }
    return ImageFailure(env, "IMAGE_DECODE_FAILED", "empty image bytes");
  }
  const auto* data = reinterpret_cast<const uint8_t*>(bytes);
  auto probe = sherpa_onnx::image::ImageDecoder::ProbeBytes(
      data, static_cast<size_t>(len));
  if (probe.ok && probe.format == sherpa_onnx::image::DecodeFormat::Heic &&
      (probe.codedWidth <= 0 || probe.codedHeight <= 0)) {
    int w = 0;
    int h = 0;
    if (sherpa_onnx::image::AImageDecoderBackend::ProbeHeader(
            data, static_cast<size_t>(len), &w, &h)) {
      probe.codedWidth = w;
      probe.codedHeight = h;
    }
  }
  env->ReleaseByteArrayElements(jBytes, bytes, JNI_ABORT);
  if (!probe.ok) return ImageFailure(env, probe.errorCode, probe.errorMessage);
  const char* name = DecodeFormatName(probe.format);
  LOGI("image.probe format=%s %dx%d", name, probe.codedWidth,
       probe.codedHeight);
  return JniResult(env, [&] {
    return BuildImageProbeJsValue(probe.format, probe.codedWidth, probe.codedHeight);
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeExportFrame(
    JNIEnv* env, jclass, jstring jBufferId, jint frameIndex, jstring jOutPath,
    jstring jResultKind, jstring jResultPath, jstring jFormat, jint quality, jint maxSide,
    jstring jEncodePolicy) {
  const std::string bufferId = sherpaonnx::JStringToUtf8(env, jBufferId);
  const std::string outPath = sherpaonnx::JStringToUtf8(env, jOutPath);
  const std::string formatName = sherpaonnx::JStringToUtf8(env, jFormat);

  sherpa_onnx::image::ExportFormat format = sherpa_onnx::image::ExportFormat::Jpeg;
  if (!sherpa_onnx::image::ParseExportFormat(formatName, &format)) {
    return ImageFailure(env, "IMAGE_INVALID_ARGUMENT", "unsupported export format");
  }

  sherpa_onnx::image::ExportOptions opts;
  opts.format = format;
  opts.quality = quality;
  opts.maxSide = maxSide;
  opts.encodePolicy = sherpaonnx::JStringToUtf8(env, jEncodePolicy);

  const auto result = sherpa_onnx::image::ExportFrameToFile(
      bufferId, frameIndex, outPath, opts);
  if (!result.ok) return ImageFailure(env, result.errorCode, result.errorMessage);
  LOGI("[SherpaOnnx:image] exportFrame buffer=%s frame=%d format=%s "
       "provider=%s tier=%s origin=%s",
       bufferId.c_str(), frameIndex, formatName.c_str(),
       result.codecProvider.c_str(), result.codecTier.c_str(), result.codecOrigin.c_str());
  return JniResult(env, [&] {
    auto out = BuildImageExportJsValue(result, sherpaonnx::JStringToUtf8(env, jResultKind),
                                      sherpaonnx::JStringToUtf8(env, jResultPath));
    out.Set("ok", so::Value::Bool(true));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeEnsureFrame(
    JNIEnv* env, jclass, jstring jBufferId, jint frameIndex) {
  auto ensured = sherpa_onnx::image::ImageRegistry::Instance().EnsureFrame(
      sherpaonnx::JStringToUtf8(env, jBufferId), frameIndex);
  if (!ensured.ok) return ImageFailure(env, ensured.errorCode, ensured.errorMessage);
  return JniResult(env, [&] { return BuildImageFrameInfoJsValue(ensured.info); });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeCreateFrameBitmap(
    JNIEnv* env, jclass, jstring jBufferId, jint frameIndex, jint maxSide) {
  sherpa_onnx::image::RgbFrame scratch;
  const uint8_t* rgb = nullptr;
  int width = 0;
  int height = 0;
  sherpa_onnx::image::ImageRegistry::FramePin pin;
  if (!sherpa_onnx::image::ResolveFrameRgb(sherpaonnx::JStringToUtf8(env, jBufferId),
                                           frameIndex, maxSide, scratch, &rgb,
                                           &width, &height, &pin) ||
      !rgb || width <= 0 || height <= 0) {
    return nullptr;
  }

  jclass bitmapClass = env->FindClass("android/graphics/Bitmap");
  if (!bitmapClass) return nullptr;
  jclass configClass = env->FindClass("android/graphics/Bitmap$Config");
  if (!configClass) {
    env->DeleteLocalRef(bitmapClass);
    return nullptr;
  }
  jfieldID argbField = env->GetStaticFieldID(
      configClass, "ARGB_8888", "Landroid/graphics/Bitmap$Config;");
  jmethodID createBitmap = env->GetStaticMethodID(
      bitmapClass, "createBitmap",
      "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
  if (!argbField || !createBitmap) {
    env->DeleteLocalRef(configClass);
    env->DeleteLocalRef(bitmapClass);
    return nullptr;
  }
  jobject config = env->GetStaticObjectField(configClass, argbField);
  env->DeleteLocalRef(configClass);
  if (!config) {
    env->DeleteLocalRef(bitmapClass);
    return nullptr;
  }

  jobject bitmap = env->CallStaticObjectMethod(bitmapClass, createBitmap, width,
                                               height, config);
  env->DeleteLocalRef(config);
  env->DeleteLocalRef(bitmapClass);
  if (!bitmap || env->ExceptionCheck()) {
    if (env->ExceptionCheck()) env->ExceptionClear();
    return nullptr;
  }

  AndroidBitmapInfo info;
  if (AndroidBitmap_getInfo(env, bitmap, &info) != ANDROID_BITMAP_RESULT_SUCCESS ||
      info.format != ANDROID_BITMAP_FORMAT_RGBA_8888 ||
      static_cast<int>(info.width) != width ||
      static_cast<int>(info.height) != height) {
    return nullptr;
  }

  void* pixels = nullptr;
  if (AndroidBitmap_lockPixels(env, bitmap, &pixels) !=
          ANDROID_BITMAP_RESULT_SUCCESS ||
      !pixels) {
    return nullptr;
  }

  // Android Bitmap ARGB_8888 is stored as RGBA byte order on little-endian
  // (R,G,B,A in memory). Fill row-by-row respecting stride.
  auto* dstBase = static_cast<uint8_t*>(pixels);
  for (int y = 0; y < height; ++y) {
    uint8_t* row = dstBase + static_cast<size_t>(y) * info.stride;
    const uint8_t* src =
        rgb + static_cast<size_t>(y) * static_cast<size_t>(width) * 3u;
    for (int x = 0; x < width; ++x) {
      row[x * 4 + 0] = src[x * 3 + 0];
      row[x * 4 + 1] = src[x * 3 + 1];
      row[x * 4 + 2] = src[x * 3 + 2];
      row[x * 4 + 3] = 255;
    }
  }
  AndroidBitmap_unlockPixels(env, bitmap);
  return bitmap;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeCreateLive(
    JNIEnv* env, jclass, jint ringFrames, jboolean sessionRetention) {
  sherpa_onnx::image::LiveImageOptions opts;
  opts.ringFrames = ringFrames;
  opts.retention = sessionRetention ? sherpa_onnx::image::ImageRetention::Session
                                    : sherpa_onnx::image::ImageRetention::None;
  auto created =
      sherpa_onnx::image::ImageRegistry::Instance().CreateLive(opts);
  return ImageInfoResult(env, created.info);
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeAppendLive(
    JNIEnv* env, jclass, jstring jBufferId, jbyteArray jBytes) {
  const std::string bufferId = sherpaonnx::JStringToUtf8(env, jBufferId);
  if (!jBytes) {
    return ImageFailure(env, "IMAGE_INVALID_ARGUMENT", "bytes required");
  }
  const jsize len = env->GetArrayLength(jBytes);
  jbyte* bytes = env->GetByteArrayElements(jBytes, nullptr);
  std::vector<uint8_t> blob(static_cast<size_t>(len));
  if (bytes && len > 0) {
    std::memcpy(blob.data(), bytes, static_cast<size_t>(len));
    env->ReleaseByteArrayElements(jBytes, bytes, JNI_ABORT);
  }
  auto st = sherpa_onnx::image::ImageRegistry::Instance().AppendLiveCompressed(
      bufferId, std::move(blob));
  if (!st.ok) return ImageFailure(env, st.errorCode, st.errorMessage);
  return JniResult(env, [] {
    auto out = so::Value::MakeMap();
    out.Set("ok", so::Value::Bool(true));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_image_ImageBufferNative_nativeFinishLive(JNIEnv* env, jclass,
                                                             jstring jBufferId) {
  auto st = sherpa_onnx::image::ImageRegistry::Instance().FinishLive(
      sherpaonnx::JStringToUtf8(env, jBufferId));
  if (!st.ok) return ImageFailure(env, st.errorCode, st.errorMessage);
  sherpa_onnx::image::ImageBufferInfo info;
  sherpa_onnx::image::ImageRegistry::Instance().GetInfo(
      sherpaonnx::JStringToUtf8(env, jBufferId), info);
  return ImageInfoResult(env, info);
}

}  // extern "C"
