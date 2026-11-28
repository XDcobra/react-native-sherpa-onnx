#ifdef __ANDROID__

#include "platform/android/TextRasterizerAndroid.h"

#include "jni/jni_utf8.h"
#include <pthread.h>

#include <mutex>
#include <vector>

#include "VideoLog.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

namespace {

JavaVM* gVm = nullptr;
jclass gClass = nullptr;
jmethodID gRun = nullptr;
jclass gOut = nullptr;
jfieldID gError = nullptr;
jfieldID gWidth = nullptr;
jfieldID gHeight = nullptr;
jfieldID gBlock = nullptr;
jfieldID gLines = nullptr;
jfieldID gWordRects = nullptr;
jfieldID gRtl = nullptr;
jfieldID gLayers = nullptr;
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

bool ClearException(JNIEnv* env, const char* what) {
  if (!env->ExceptionCheck()) return false;
  env->ExceptionDescribe();
  env->ExceptionClear();
  VIDEO_LOGW("video.text %s threw", what);
  return true;
}

/** The request as the Java side's parameter array (see TextRaster.java). */
std::vector<double> Params(const TextRequest& r) {
  std::vector<double> p(42, 0.0);
  auto rgba = [&](size_t i, const Rgba& c) {
    p[i] = c.r;
    p[i + 1] = c.g;
    p[i + 2] = c.b;
    p[i + 3] = c.a;
  };
  p[0] = r.weight;
  p[1] = r.italic ? 1 : 0;
  p[2] = r.sizePx;
  p[3] = r.align == Align::Left ? 0 : (r.align == Align::Center ? 1 : 2);
  p[4] = r.maxWidthPx;
  rgba(5, r.fill);
  p[9] = r.strokePx;
  rgba(10, r.stroke);
  p[14] = r.hasShadow ? 1 : 0;
  p[15] = r.shadowDx;
  p[16] = r.shadowDy;
  p[17] = r.shadowBlur;
  rgba(18, r.shadow);
  p[22] = r.hasBox ? 1 : 0;
  rgba(23, r.box);
  p[27] = r.boxPadPx;
  p[28] = r.boxRadiusPx;
  p[29] = r.hasHighlightColor ? 1 : 0;
  rgba(30, r.highlightColor);
  p[34] = r.hasHighlightBox ? 1 : 0;
  rgba(35, r.highlightBoxColor);
  p[39] = r.highlightPadPx;
  p[40] = r.highlightRadiusPx;
  p[41] = r.bleedPx;
  return p;
}

std::vector<float> FloatArray(JNIEnv* env, jobject obj, jfieldID f) {
  std::vector<float> v;
  auto arr = static_cast<jfloatArray>(env->GetObjectField(obj, f));
  if (arr == nullptr) return v;
  const jsize n = env->GetArrayLength(arr);
  v.resize(static_cast<size_t>(n));
  if (n > 0) env->GetFloatArrayRegion(arr, 0, n, v.data());
  env->DeleteLocalRef(arr);
  return v;
}

class AndroidTextRasterizer : public TextRasterizer {
 public:
  Status Layout(const TextRequest& r, TextLayout* layout) override {
    return Run(r, layout, nullptr);
  }
  Status Render(const TextRequest& r, TextLayout* layout, TextLayers* layers) override {
    return Run(r, layout, layers);
  }

 private:
  Status Run(const TextRequest& r, TextLayout* layout, TextLayers* layers) {
    JNIEnv* env = Env();
    if (env == nullptr || gClass == nullptr) {
      return Status::Fail(kErrComposeTextFailed, "the text engine is not available");
    }
    // Not NewStringUTF: that takes modified UTF-8, and the text is UTF-16 already.
    jstring jText = env->NewString(reinterpret_cast<const jchar*>(r.text.data()),
                                   static_cast<jsize>(r.text.size()));
    jstring jFamily = sherpaonnx::NewJStringUtf8(env, r.family);
    jstring jFile = sherpaonnx::NewJStringUtf8(env, r.file);
    const std::vector<double> p = Params(r);
    jdoubleArray jP = env->NewDoubleArray(static_cast<jsize>(p.size()));
    env->SetDoubleArrayRegion(jP, 0, static_cast<jsize>(p.size()), p.data());
    std::vector<jint> words;
    for (const auto& w : r.words) {
      words.push_back(w.first);
      words.push_back(w.second);
    }
    jintArray jWords = env->NewIntArray(static_cast<jsize>(words.size()));
    if (!words.empty()) {
      env->SetIntArrayRegion(jWords, 0, static_cast<jsize>(words.size()), words.data());
    }
    jobject out = env->CallStaticObjectMethod(gClass, gRun, jText, jFamily, jFile, jP, jWords,
                                              layers != nullptr ? JNI_TRUE : JNI_FALSE);
    env->DeleteLocalRef(jText);
    env->DeleteLocalRef(jFamily);
    env->DeleteLocalRef(jFile);
    env->DeleteLocalRef(jP);
    env->DeleteLocalRef(jWords);
    if (ClearException(env, "run") || out == nullptr) {
      return Status::Fail(kErrComposeTextFailed, "the text engine failed");
    }
    Status st = Read(env, out, layout, layers, r);
    env->DeleteLocalRef(out);
    return st;
  }

  static Status Read(JNIEnv* env, jobject out, TextLayout* layout, TextLayers* layers,
                     const TextRequest& r) {
    auto err = static_cast<jstring>(env->GetObjectField(out, gError));
    if (err != nullptr) {
      const char* c = env->GetStringUTFChars(err, nullptr);
      std::string msg = c ? c : "";
      if (c) env->ReleaseStringUTFChars(err, c);
      env->DeleteLocalRef(err);
      return Status::Fail(kErrInvalidArgument, msg);
    }
    layout->width = env->GetIntField(out, gWidth);
    layout->height = env->GetIntField(out, gHeight);
    layout->rtl = env->GetBooleanField(out, gRtl) == JNI_TRUE;
    const auto block = FloatArray(env, out, gBlock);
    if (block.size() < 4) {
      return Status::Fail(kErrComposeTextFailed, "the text engine reported no block");
    }
    layout->block = {block[0], block[1], block[2], block[3]};
    const auto lines = FloatArray(env, out, gLines);
    layout->lines.clear();
    for (size_t i = 0; i + 6 < lines.size(); i += 7) {
      LineInfo l;
      l.start = static_cast<int>(lines[i]);
      l.end = static_cast<int>(lines[i + 1]);
      l.x = lines[i + 2];
      l.y = lines[i + 3];
      l.w = lines[i + 4];
      l.h = lines[i + 5];
      l.baseline = lines[i + 6];
      layout->lines.push_back(l);
    }
    const auto rects = FloatArray(env, out, gWordRects);
    layout->wordRects.assign(r.words.size(), {});
    for (size_t i = 0; i + 4 < rects.size(); i += 5) {
      const size_t w = static_cast<size_t>(rects[i]);
      if (w < layout->wordRects.size()) {
        layout->wordRects[w].push_back({rects[i + 1], rects[i + 2], rects[i + 3], rects[i + 4]});
      }
    }
    if (layers != nullptr) {
      auto arr = static_cast<jobjectArray>(env->GetObjectField(out, gLayers));
      if (arr != nullptr) {
        for (int l = 0; l < kTextLayerCount; ++l) {
          auto bytes = static_cast<jbyteArray>(env->GetObjectArrayElement(arr, l));
          if (bytes == nullptr) continue;
          const jsize n = env->GetArrayLength(bytes);
          layers->layer[l].resize(static_cast<size_t>(n));
          env->GetByteArrayRegion(bytes, 0, n, reinterpret_cast<jbyte*>(layers->layer[l].data()));
          env->DeleteLocalRef(bytes);
        }
        env->DeleteLocalRef(arr);
      }
    }
    return Status::Ok();
  }
};

}  // namespace

bool InitTextRasterBridge(JNIEnv* env) {
  std::lock_guard<std::mutex> lock(gMu);
  if (gClass != nullptr) return true;
  if (env == nullptr || env->GetJavaVM(&gVm) != JNI_OK) return false;
  jclass c = env->FindClass("com/sherpaonnx/video/text/TextRaster");
  if (c == nullptr) {
    ClearException(env, "FindClass");
    return false;
  }
  jclass o = env->FindClass("com/sherpaonnx/video/text/TextRaster$Out");
  if (o == nullptr) {
    ClearException(env, "FindClass Out");
    return false;
  }
  gClass = static_cast<jclass>(env->NewGlobalRef(c));
  gOut = static_cast<jclass>(env->NewGlobalRef(o));
  env->DeleteLocalRef(c);
  env->DeleteLocalRef(o);
  gRun = env->GetStaticMethodID(gClass, "run",
                                "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;[D[IZ)"
                                "Lcom/sherpaonnx/video/text/TextRaster$Out;");
  gError = env->GetFieldID(gOut, "error", "Ljava/lang/String;");
  gWidth = env->GetFieldID(gOut, "width", "I");
  gHeight = env->GetFieldID(gOut, "height", "I");
  gBlock = env->GetFieldID(gOut, "block", "[F");
  gLines = env->GetFieldID(gOut, "lines", "[F");
  gWordRects = env->GetFieldID(gOut, "wordRects", "[F");
  gRtl = env->GetFieldID(gOut, "rtl", "Z");
  gLayers = env->GetFieldID(gOut, "layers", "[[B");
  if (ClearException(env, "GetMethodID") || gRun == nullptr || gError == nullptr ||
      gLayers == nullptr) {
    env->DeleteGlobalRef(gClass);
    env->DeleteGlobalRef(gOut);
    gClass = nullptr;
    gOut = nullptr;
    return false;
  }
  return true;
}

std::unique_ptr<TextRasterizer> CreateAndroidTextRasterizer() {
  if (gClass == nullptr) return nullptr;
  return std::make_unique<AndroidTextRasterizer>();
}

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
