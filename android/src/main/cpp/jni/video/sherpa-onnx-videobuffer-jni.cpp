#include "platform/android/AndroidGpuExport.h"
#include "encode/GpuExportVideo.h"
#include "VideoFrameAccess.h"
#include "jni/jni_utf8.h"
#include "VideoImageBridge.h"
#include "VideoLog.h"
#include "VideoRegistry.h"
#include "codec/CodecEvents.h"
#include "codec/CodecRuntime.h"
#include "codec/CodecTypes.h"
#include "AudioRegistry.h"
#include "audio/LiveAudioTap.h"
#include "audio/VideoAudioExtractor.h"
#include "core/Uuid.h"
#include "decode/DecoderBackend.h"
#include "decode/DecoderPool.h"
#include "live/LiveIngest.h"
#include "live/LiveVideoEntry.h"
#include "demux/FfmpegProbe.h"
#include "encode/EncoderBackend.h"
#include "encode/HdrExportSupport.h"
#include "mix/AudioMixer.h"
#include "encode/VideoExportSession.h"
#include "platform/android/AMediaCodecDecoder.h"
#include "platform/android/AMediaCodecEncoder.h"
#include "platform/android/TextRasterizerAndroid.h"
#include "platform/android/LayerMediaAndroid.h"
#include "compose/DecoderBudget.h"

#include <jni.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/android/SurfaceTextureBridge.h"

#define TAG "SherpaOnnx:video"
#if defined(__ANDROID__)
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#endif

using sherpa_onnx::video::DecoderClass;
using sherpa_onnx::video::DecoderPool;
using sherpa_onnx::video::ImageBridgeRequest;
using sherpa_onnx::video::LiveIngest;
using sherpa_onnx::video::LiveIngestOptions;
using sherpa_onnx::video::LiveVideoOptions;
using sherpa_onnx::video::MemoryPressureLevel;
using sherpa_onnx::video::SpoolRetentionMode;
using sherpa_onnx::video::VideoRegistry;
using sherpa_onnx::video::SetVideoLogEnabled;

namespace {

JavaVM* gVm = nullptr;
jclass gVideoServiceClass = nullptr;
jmethodID gEmitMid = nullptr;

JNIEnv* EnvOrAttach(bool* attached) {
  *attached = false;
  if (gVm == nullptr) return nullptr;
  JNIEnv* env = nullptr;
  const jint got = gVm->GetEnv(reinterpret_cast<void**>(&env), JNI_VERSION_1_6);
  if (got == JNI_OK) return env;
  if (got != JNI_EDETACHED) return nullptr;
#if defined(__ANDROID__)
  if (gVm->AttachCurrentThread(&env, nullptr) != 0) return nullptr;
#else
  if (gVm->AttachCurrentThread(reinterpret_cast<void**>(&env), nullptr) != 0) {
    return nullptr;
  }
#endif
  *attached = true;
  return env;
}

void EmitVideoEvent(const std::string& eventName, const std::string& type,
                    const std::string& bufferId, const std::string& json) {
  if (gVm == nullptr || gVideoServiceClass == nullptr || gEmitMid == nullptr) {
    return;
  }
  bool attached = false;
  JNIEnv* env = EnvOrAttach(&attached);
  if (env == nullptr) return;
  jstring jn = sherpaonnx::NewJStringUtf8(env, eventName);
  jstring jt = sherpaonnx::NewJStringUtf8(env, type);
  jstring jb = sherpaonnx::NewJStringUtf8(env, bufferId);
  jstring jp = sherpaonnx::NewJStringUtf8(env, json);
  env->CallStaticVoidMethod(gVideoServiceClass, gEmitMid, jn, jt, jb, jp);
  env->DeleteLocalRef(jn);
  env->DeleteLocalRef(jt);
  env->DeleteLocalRef(jb);
  env->DeleteLocalRef(jp);
  if (attached) {
    gVm->DetachCurrentThread();
  }
}

void InstallAndroidEventSink(JNIEnv* env) {
  env->GetJavaVM(&gVm);
  if (gVideoServiceClass == nullptr) {
    jclass cls = env->FindClass("com/sherpaonnx/video/VideoBufferService");
    if (cls == nullptr) {
      VIDEO_LOGE("video.event VideoBufferService class not found");
      return;
    }
    gVideoServiceClass = static_cast<jclass>(env->NewGlobalRef(cls));
    env->DeleteLocalRef(cls);
    gEmitMid = env->GetStaticMethodID(
        gVideoServiceClass, "emitNative",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
    if (gEmitMid == nullptr) {
      VIDEO_LOGE("video.event emitNative method not found");
      return;
    }
  }
  VideoRegistry::Instance().SetEventSink(
      [](const std::string& type, const std::string& bufferId,
         const std::string& json) {
        EmitVideoEvent("SherpaOnnxVideoEvent", type, bufferId, json);
      });
  LOGI("VideoBuffer Android event sink installed");
}

std::string JstringToStd(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (!chars) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
  return out;
}

/**
 * A Java string as standard UTF-8. `GetStringUTFChars` gives modified UTF-8
 * (an emoji as two 3-byte surrogates), which the texts parser rightly refuses.
 */
std::string JstringToUtf8(JNIEnv* env, jstring value) {
  if (!value) return {};
  const jsize n = env->GetStringLength(value);
  const jchar* u = env->GetStringChars(value, nullptr);
  if (!u) return {};
  std::string out;
  out.reserve(static_cast<size_t>(n) * 2);
  for (jsize i = 0; i < n; ++i) {
    uint32_t cp = u[i];
    if (cp >= 0xD800 && cp < 0xDC00 && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] < 0xE000) {
      cp = 0x10000 + ((cp - 0xD800) << 10) + (u[i + 1] - 0xDC00);
      ++i;
    }
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
    } else if (cp < 0x800) {
      out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
      out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    } else {
      out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
      out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
    }
  }
  env->ReleaseStringChars(value, u);
  return out;
}

jobject NewHashMap(JNIEnv* env, jmethodID* outPut) {
  jclass mapClass = env->FindClass("java/util/HashMap");
  jmethodID init = env->GetMethodID(mapClass, "<init>", "()V");
  jmethodID put = env->GetMethodID(
      mapClass, "put",
      "(Ljava/lang/Object;Ljava/lang/Object;)Ljava/lang/Object;");
  jobject map = env->NewObject(mapClass, init);
  if (outPut) *outPut = put;
  env->DeleteLocalRef(mapClass);
  return map;
}

void PutString(JNIEnv* env, jobject map, jmethodID put, const char* k,
               const std::string& v) {
  jstring jk = env->NewStringUTF(k);
  jstring jv = sherpaonnx::NewJStringUtf8(env, v);
  env->CallObjectMethod(map, put, jk, jv);
  env->DeleteLocalRef(jk);
  env->DeleteLocalRef(jv);
}

void PutLong(JNIEnv* env, jobject map, jmethodID put, const char* k, int64_t v) {
  jclass lc = env->FindClass("java/lang/Long");
  jmethodID box = env->GetStaticMethodID(lc, "valueOf", "(J)Ljava/lang/Long;");
  jobject jv = env->CallStaticObjectMethod(lc, box, static_cast<jlong>(v));
  jstring jk = env->NewStringUTF(k);
  env->CallObjectMethod(map, put, jk, jv);
  env->DeleteLocalRef(jk);
  env->DeleteLocalRef(jv);
  env->DeleteLocalRef(lc);
}

jobject InfoToMap(JNIEnv* env, const sherpa_onnx::video::VideoBufferInfo& info) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  PutString(env, map, put, "bufferId", info.bufferId);
  PutString(env, map, put, "kind",
            info.kind == sherpa_onnx::video::VideoKind::Live
                ? "liveVideoBuffer"
                : "offlineVideoBuffer");
  const char* state = "immutable";
  if (info.state == sherpa_onnx::video::VideoBufferState::Recording) {
    state = "recording";
  } else if (info.state == sherpa_onnx::video::VideoBufferState::Finished) {
    state = "finished";
  }
  PutString(env, map, put, "state", state);
  PutLong(env, map, put, "frameCount", info.frameCount);
  PutLong(env, map, put, "liveEdgeUs", info.liveEdgeUs);
  PutLong(env, map, put, "totalFramesWritten", info.totalFramesWritten);
  PutLong(env, map, put, "ringEvictedFrames", info.ringEvictedFrames);
  PutString(env, map, put, "hasActiveSpool", info.hasActiveSpool ? "true" : "false");
  PutLong(env, map, put, "seekableStartUs", info.seekableRange.startUs);
  PutLong(env, map, put, "seekableEndUs", info.seekableRange.endUs);
  if (info.audio) {
    PutString(env, map, put, "audioCodec",
              info.audio->codecName.empty()
                  ? sherpa_onnx::video::AudioCodecName(info.audio->codec)
                  : info.audio->codecName);
    PutString(env, map, put, "audioDecodable",
              info.audio->decodable ? "true" : "false");
    PutLong(env, map, put, "audioSampleRate", info.audio->sampleRate);
    PutLong(env, map, put, "audioChannels", info.audio->channels);
    PutLong(env, map, put, "audioStartUs", info.audioRange.startUs);
    PutLong(env, map, put, "audioDurationUs",
            info.audioRange.endUs > info.audioRange.startUs
                ? info.audioRange.endUs - info.audioRange.startUs
                : 0);
  }
  if (!info.decoderJson.empty()) {
    PutString(env, map, put, "decoder", info.decoderJson);
  }
  return map;
}

}  // namespace

extern "C" {

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeInit(JNIEnv* env, jclass,
                                                       jstring cacheDir,
                                                       jlong totalRam,
                                                       jboolean debug) {
  auto& reg = VideoRegistry::Instance();
  reg.SetCacheDir(JstringToStd(env, cacheDir));
  reg.ConfigureRam(static_cast<uint64_t>(totalRam));
  SetVideoLogEnabled(debug == JNI_TRUE);
  sherpa_onnx::video::RegisterDecoderFactory([]() {
    return std::unique_ptr<sherpa_onnx::video::DecoderBackend>(
        new sherpa_onnx::video::AMediaCodecDecoder());
  });
  sherpa_onnx::video::RegisterEncoderFactory([]() {
    return std::unique_ptr<sherpa_onnx::video::EncoderBackend>(
        new sherpa_onnx::video::AMediaCodecEncoder());
  });
  InstallAndroidEventSink(env);
  // The GPU input's SurfaceTexture bridge class, resolved on this
  // Java-initiated thread (the app class loader). Nothing is probed here.
  if (!sherpa_onnx::video::InitSurfaceTextureBridge(env)) {
    LOGI("VideoBuffer SurfaceTexture bridge unavailable");
  }
  // The text engine of E26 texts (StaticLayout), resolved the same way.
  if (!sherpa_onnx::video::compose::text::InitTextRasterBridge(env)) {
    LOGI("VideoBuffer text engine bridge unavailable");
  }
  // E24: layer images (ImageDecoder / BitmapFactory) and the decoder budget's
  // hardware numbers (MediaCodecInfo), resolved the same way.
  if (!sherpa_onnx::video::compose::InitLayerMediaBridge(env, static_cast<int64_t>(totalRam))) {
    LOGI("VideoBuffer layer media bridge unavailable");
  }
  // The export renders on the GPU compositor (G5); its device is made per export.
  sherpa_onnx::video::compose::RegisterAndroidGpuExportPlatform();
  sherpa_onnx::codec::SetEventSink([](const std::string& json) {
    EmitVideoEvent("SherpaOnnxCodecEvent", "codec", "", json);
  });
  const int n = reg.SweepOrphans();
  LOGI("VideoBuffer init orphanSweep=%d", n);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeConfigureDecoderBudget(
    JNIEnv*, jclass, jint cpu, jint display) {
  if (cpu > 0) {
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu,
                                           static_cast<int>(cpu));
  }
  if (display > 0) {
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display,
                                           static_cast<int>(display));
  }
  LOGI("VideoBuffer decoderBudget cpu=%d display=%d",
       DecoderPool::Instance().maxSessions(DecoderClass::Cpu),
       DecoderPool::Instance().maxSessions(DecoderClass::Display));
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeConfigureCodecs(
    JNIEnv* env, jclass, jstring videoDecode, jstring videoDisplay,
    jstring videoEncode, jstring imageDecode, jstring imageEncode, jint hwDec,
    jint hwDisp, jint hwEnc, jint swDec, jint swEnc, jint img) {
  const int budgets[6] = {hwDec, hwDisp, hwEnc, swDec, swEnc, img};
  auto toUtf = [&](jstring s) -> std::string {
    if (!s) return {};
    const char* c = env->GetStringUTFChars(s, nullptr);
    std::string out = c ? c : "";
    if (c) env->ReleaseStringUTFChars(s, c);
    return out;
  };
  const std::string vd = toUtf(videoDecode);
  const std::string vdi = toUtf(videoDisplay);
  const std::string ve = toUtf(videoEncode);
  const std::string imgP = toUtf(imageDecode);
  const std::string imgE = toUtf(imageEncode);
  auto st = sherpa_onnx::codec::CodecRuntime::Instance().ConfigureFromNative(
      vd.empty() ? nullptr : vd.c_str(), vdi.empty() ? nullptr : vdi.c_str(),
      ve.empty() ? nullptr : ve.c_str(), imgP.empty() ? nullptr : imgP.c_str(),
      imgE.empty() ? nullptr : imgE.c_str(), budgets);
  if (hwDec > 0) {
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Cpu, hwDec);
  }
  if (hwDisp > 0) {
    DecoderPool::Instance().SetMaxSessions(DecoderClass::Display, hwDisp);
  }
  if (!st.ok) {
    return sherpaonnx::NewJStringUtf8(env, st.errorCode);
  }
  return nullptr;
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeGetCodecInfo(JNIEnv* env,
                                                               jclass) {
  const std::string json =
      sherpa_onnx::codec::CodecRuntime::Instance().InfoJson();
  return sherpaonnx::NewJStringUtf8(env, json);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeRegisterVideoCodec(
    JNIEnv* env, jclass, jstring name, jstring codec, jboolean encoder,
    jboolean hardware, jint minW, jint minH, jint maxW, jint maxH, jint alignW,
    jint alignH, jlong maxBlocks, jint blockW, jint blockH, jint maxInstances,
    jdouble fps1080, jintArray profiles, jboolean hdrEditing, jboolean hlgEditing) {
  const std::string n = JstringToStd(env, name);
  const std::string c = JstringToStd(env, codec);
  std::vector<int> listed;
  if (profiles != nullptr) {
    const jsize count = env->GetArrayLength(profiles);
    listed.resize(static_cast<size_t>(count));
    if (count > 0) {
      env->GetIntArrayRegion(profiles, 0, count, reinterpret_cast<jint*>(listed.data()));
    }
  }
  sherpa_onnx::video::RegisterNamedVideoCodec(
      n.c_str(), c.c_str(), encoder == JNI_TRUE, hardware == JNI_TRUE, minW,
      minH, maxW, maxH, alignW, alignH, static_cast<int64_t>(maxBlocks), blockW,
      blockH, maxInstances, fps1080, listed, hdrEditing == JNI_TRUE, hlgEditing == JNI_TRUE);
}

/**
 * Applies the trim level and returns what the SDK dropped:
 * [critical (0/1), frameCacheBytesBefore, frameCacheBytesAfter, videoBuffers,
 *  decodeSessionsDropped, idleDecodersClosed (0/1), budgetUsedBytes,
 *  budgetLimitBytes].
 */
JNIEXPORT jlongArray JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeOnTrimMemory(JNIEnv* env,
                                                              jclass,
                                                              jint level) {
  const auto lv = sherpa_onnx::video::MemoryPressureLevelFromAndroidTrim(level);
  const auto r = VideoRegistry::Instance().OnMemoryPressure(lv);
  const jlong values[8] = {
      lv == MemoryPressureLevel::Critical ? 1 : 0,
      static_cast<jlong>(r.frameCacheBytesBefore),
      static_cast<jlong>(r.frameCacheBytesAfter),
      static_cast<jlong>(r.videoBuffers),
      static_cast<jlong>(r.decodeSessionsDropped),
      r.idleDecodersClosed ? 1 : 0,
      static_cast<jlong>(r.budgetUsedBytes),
      static_cast<jlong>(r.budgetLimitBytes),
  };
  jlongArray out = env->NewLongArray(8);
  if (out != nullptr) {
    env->SetLongArrayRegion(out, 0, 8, values);
  }
  return out;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeCreateOfflineFromFile(
    JNIEnv* env, jclass, jstring jPath) {
  auto r = VideoRegistry::Instance().CreateOfflineFromFile(JstringToStd(env, jPath));
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!r.ok()) {
    PutString(env, map, put, "errorCode", r.status.errorCode);
    PutString(env, map, put, "errorMessage", r.status.errorMessage);
    return map;
  }
  env->DeleteLocalRef(map);
  return InfoToMap(env, r.value->Info());
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeCreateLive(JNIEnv* env, jclass,
                                                            jint ringSeconds,
                                                            jint retentionMode,
                                                            jstring jPath) {
  LiveVideoOptions opts;
  opts.ringSeconds = ringSeconds > 0 ? ringSeconds : 10;
  switch (retentionMode) {
    case 1:
      opts.spool.mode = SpoolRetentionMode::None;
      break;
    case 2:
      opts.spool.mode = SpoolRetentionMode::MaxSeconds;
      break;
    case 3:
      opts.spool.mode = SpoolRetentionMode::Path;
      opts.spool.directory = JstringToStd(env, jPath);
      break;
    default:
      opts.spool.mode = SpoolRetentionMode::Session;
      break;
  }
  auto r = VideoRegistry::Instance().CreateLive(opts);
  return InfoToMap(env, r.value->Info());
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeGetInfo(JNIEnv* env, jclass,
                                                         jstring jId) {
  auto e = VideoRegistry::Instance().Get(JstringToStd(env, jId));
  if (!e) return nullptr;
  return InfoToMap(env, e->Info());
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeRelease(JNIEnv* env, jclass,
                                                         jstring jId) {
  return VideoRegistry::Instance().Release(JstringToStd(env, jId)) ? JNI_TRUE
                                                                  : JNI_FALSE;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeFinalizeLive(JNIEnv* env,
                                                              jclass,
                                                              jstring jId) {
  auto live = VideoRegistry::Instance().GetLive(JstringToStd(env, jId));
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!live) {
    PutString(env, map, put, "errorCode", "VIDEO_BUFFER_NOT_FOUND");
    return map;
  }
  auto st = live->Finish();
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  env->DeleteLocalRef(map);
  return InfoToMap(env, live->Info());
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeIngestFile(JNIEnv* env, jclass,
                                                            jstring jId,
                                                            jstring jPath,
                                                            jboolean realtime,
                                                            jboolean includeAudio) {
  auto live = VideoRegistry::Instance().GetLive(JstringToStd(env, jId));
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!live) {
    PutString(env, map, put, "errorCode", "VIDEO_BUFFER_NOT_FOUND");
    return map;
  }
  LiveIngestOptions opts;
  opts.pacing = realtime ? sherpa_onnx::video::IngestPacing::Realtime
                         : sherpa_onnx::video::IngestPacing::AsFast;
  opts.includeAudio = includeAudio == JNI_TRUE;
  auto st = LiveIngest::Run(JstringToStd(env, jPath), live.get(), opts);
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  env->DeleteLocalRef(map);
  return InfoToMap(env, live->Info());
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeCreateImageFromVideo(
    JNIEnv* env, jclass, jstring jId, jint sampling, jint uniform, jdouble fps,
    jint maxSide, jlongArray jTimes, jlong cancelAddr, jobject progress) {
  ImageBridgeRequest req;
  req.sampling = static_cast<sherpa_onnx::video::SamplingMode>(sampling);
  req.uniformCount = uniform;
  req.fps = fps;
  req.maxSide = maxSide;
  if (jTimes) {
    const jsize n = env->GetArrayLength(jTimes);
    req.timesUs.resize(static_cast<size_t>(n));
    env->GetLongArrayRegion(jTimes, 0, n, reinterpret_cast<jlong*>(req.timesUs.data()));
  }
  std::atomic<bool>* cancel =
      cancelAddr != 0 ? reinterpret_cast<std::atomic<bool>*>(cancelAddr)
                      : nullptr;
  jmethodID progressMid = nullptr;
  jobject progressGlobal = nullptr;
  if (progress) {
    progressGlobal = env->NewGlobalRef(progress);
    jclass cls = env->GetObjectClass(progress);
    progressMid = env->GetMethodID(cls, "onProgress", "(IIIJ)V");
    env->DeleteLocalRef(cls);
  }
  auto r = sherpa_onnx::video::VideoImageBridge::CreateImageBuffer(
      JstringToStd(env, jId), req, cancel,
      [&](int percent, int completed, int total, int64_t ptsUs) {
        if (progressGlobal == nullptr || progressMid == nullptr) {
          return;
        }
        env->CallVoidMethod(progressGlobal, progressMid, percent, completed,
                            total, static_cast<jlong>(ptsUs));
        if (env->ExceptionCheck()) {
          VIDEO_LOGW(
              "image-from-video progress JNI exception percent=%d completed=%d",
              percent, completed);
          env->ExceptionDescribe();
          env->ExceptionClear();
        }
      });
  if (progressGlobal) {
    env->DeleteGlobalRef(progressGlobal);
  }
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  if (!r.status.ok) {
    PutString(env, map, put, "errorCode", r.status.errorCode);
    PutString(env, map, put, "errorMessage", r.status.errorMessage);
    return map;
  }
  PutString(env, map, put, "imageBufferId", r.imageBufferId);
  PutLong(env, map, put, "frameCount", r.frameCount);
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeKeyframeTimes(JNIEnv* env,
                                                               jclass,
                                                               jstring jId,
                                                               jlong fromUs,
                                                               jlong toUs,
                                                               jint maxCount) {
  auto e = VideoRegistry::Instance().Get(JstringToStd(env, jId));
  jclass al = env->FindClass("java/util/ArrayList");
  jmethodID init = env->GetMethodID(al, "<init>", "()V");
  jmethodID add = env->GetMethodID(al, "add", "(Ljava/lang/Object;)Z");
  jobject list = env->NewObject(al, init);
  if (!e || !e->timeline()) {
    env->DeleteLocalRef(al);
    return list;
  }
  auto times = e->timeline()->KeyframeTimes(fromUs, toUs,
                                            static_cast<size_t>(maxCount));
  jclass lc = env->FindClass("java/lang/Long");
  jmethodID box = env->GetStaticMethodID(lc, "valueOf", "(J)Ljava/lang/Long;");
  for (int64_t t : times) {
    jobject v = env->CallStaticObjectMethod(lc, box, static_cast<jlong>(t));
    env->CallBooleanMethod(list, add, v);
    env->DeleteLocalRef(v);
  }
  env->DeleteLocalRef(al);
  env->DeleteLocalRef(lc);
  return list;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeExtractAudioFromVideo(
    JNIEnv* env, jclass, jstring jId, jlong startUs, jlong endUs,
    jint targetRate, jstring jOutPath, jlong cancelAddr, jobject progress) {
  using sherpa_onnx::video::AudioExtractOptions;
  using sherpa_onnx::video::AudioExtractResult;
  using sherpa_onnx::video::UuidV4;
  using sherpa_onnx::video::VideoAudioExtractor;
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  auto e = VideoRegistry::Instance().Get(JstringToStd(env, jId));
  if (!e) {
    PutString(env, map, put, "errorCode", "VIDEO_BUFFER_NOT_FOUND");
    PutString(env, map, put, "errorMessage", "extract");
    return map;
  }
  AudioExtractOptions opts;
  opts.rangeStartUs = startUs;
  opts.rangeEndUs = endUs;
  opts.targetSampleRate = targetRate;
  std::string outPath = JstringToStd(env, jOutPath);
  if (outPath.empty()) {
    const std::string dir = VideoRegistry::Instance().cacheDir();
    outPath = (dir.empty() ? std::string("/tmp") : dir) + "/vid_aud_" +
              UuidV4() + ".f32";
  }
  std::atomic<bool>* cancel =
      cancelAddr != 0 ? reinterpret_cast<std::atomic<bool>*>(cancelAddr)
                      : nullptr;
  jmethodID progressMid = nullptr;
  jobject progressGlobal = nullptr;
  if (progress) {
    progressGlobal = env->NewGlobalRef(progress);
    jclass cls = env->GetObjectClass(progress);
    progressMid = env->GetMethodID(cls, "onProgress", "(IJ)V");
    env->DeleteLocalRef(cls);
  }
  AudioExtractResult result;
  auto st = VideoAudioExtractor::Run(
      e, opts, outPath, cancel,
      [&](int percent, int64_t decodedMs) {
        if (progressGlobal == nullptr || progressMid == nullptr) {
          return;
        }
        env->CallVoidMethod(progressGlobal, progressMid, percent,
                            static_cast<jlong>(decodedMs));
        if (env->ExceptionCheck()) {
          VIDEO_LOGW("extract progress JNI exception percent=%d", percent);
          env->ExceptionDescribe();
          env->ExceptionClear();
        }
      },
      &result);
  if (progressGlobal) {
    env->DeleteGlobalRef(progressGlobal);
  }
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  PutString(env, map, put, "path", result.path);
  PutLong(env, map, put, "numSamples", result.numSamples);
  PutLong(env, map, put, "sampleRate", result.sampleRate);
  PutLong(env, map, put, "mediaStartUs", result.mediaStartUs);
  PutString(env, map, put, "sourceCodec", result.sourceCodec);
  PutLong(env, map, put, "sourceSampleRate", result.sourceSampleRate);
  PutLong(env, map, put, "sourceChannels", result.sourceChannels);
  return map;
}

namespace {
std::mutex gTapMu;
std::unordered_map<std::string, std::unique_ptr<sherpa_onnx::video::LiveAudioTap>>
    gTaps;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeStartLiveAudioTap(
    JNIEnv* env, jclass, jstring jVideoId, jstring jAudioId, jint targetRate) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  const std::string videoId = JstringToStd(env, jVideoId);
  const std::string audioId = JstringToStd(env, jAudioId);
  auto entry = VideoRegistry::Instance().Get(videoId);
  if (!entry) {
    PutString(env, map, put, "errorCode", "VIDEO_BUFFER_NOT_FOUND");
    return map;
  }
  auto tap = std::make_unique<sherpa_onnx::video::LiveAudioTap>();
  auto st = tap->Start(
      entry, targetRate,
      [audioId](const float* samples, int n, int sr) {
        if (samples == nullptr || n <= 0) return;
        std::string errCode;
        std::string errMsg;
        pa_append_samples_to_live(audioId, samples, static_cast<size_t>(n), sr,
                                  &errCode, &errMsg);
      });
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  {
    std::lock_guard<std::mutex> lock(gTapMu);
    auto it = gTaps.find(videoId);
    if (it != gTaps.end()) it->second->Stop();
    gTaps[videoId] = std::move(tap);
  }
  PutString(env, map, put, "ok", "true");
  return map;
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeStopLiveAudioTap(
    JNIEnv* env, jclass, jstring jVideoId) {
  const std::string videoId = JstringToStd(env, jVideoId);
  std::unique_ptr<sherpa_onnx::video::LiveAudioTap> tap;
  {
    std::lock_guard<std::mutex> lock(gTapMu);
    auto it = gTaps.find(videoId);
    if (it == gTaps.end()) return JNI_FALSE;
    tap = std::move(it->second);
    gTaps.erase(it);
  }
  if (tap) tap->Stop();
  return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeSetDecodePolicy(
    JNIEnv* env, jclass, jstring jId, jstring jPolicy) {
  auto e = VideoRegistry::Instance().Get(JstringToStd(env, jId));
  if (!e) return;
  const std::string p = JstringToStd(env, jPolicy);
  e->SetDecodePolicy(sherpa_onnx::codec::ParsePolicy(p));
}

/** A double[] as a vector (empty for null). */
static std::vector<double> ReadDoubleArray(JNIEnv* env, jdoubleArray arr) {
  std::vector<double> out;
  if (arr == nullptr) {
    return out;
  }
  const jsize n = env->GetArrayLength(arr);
  out.resize(static_cast<size_t>(n));
  if (n > 0) {
    env->GetDoubleArrayRegion(arr, 0, n, out.data());
  }
  return out;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeExportVideo(
    JNIEnv* env, jclass, jstring jId, jstring jOutPath, jstring jFormat,
    jstring jCodec, jint bitrate, jlong fromUs, jlong toUs, jint maxSide,
    jlong cancelAddr, jobject progress, jstring jDecodePolicy,
    jstring jEncodePolicy, jstring jAudioSource, jstring jAudioBufferId,
    jlongArray jSegments, jobjectArray jOverlayPaths, jlongArray jOverlayTimes,
    jdoubleArray jOverlayRects, jobjectArray jTextCodecs,
    jobjectArray jTextLanguages, jobjectArray jTextTitles,
    jbooleanArray jTextDefaults, jintArray jTextCueCounts,
    jlongArray jTextCueTimes, jobjectArray jTextCueTexts, jstring jTextsJson,
    jdoubleArray jFraming, jstring jCompositionJson) {
  using sherpa_onnx::video::ExportAudioSource;
  using sherpa_onnx::video::ExportOverlaySpec;
  using sherpa_onnx::video::ExportPhase;
  using sherpa_onnx::video::ExportPhaseName;
  using sherpa_onnx::video::ExportRange;
  using sherpa_onnx::video::VideoCodec;
  using sherpa_onnx::video::VideoCodecFromName;
  using sherpa_onnx::video::VideoExportOptions;
  using sherpa_onnx::video::VideoExportSession;
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  auto fail = [&](const char* code, const std::string& message) {
    PutString(env, map, put, "errorCode", code);
    PutString(env, map, put, "errorMessage", message);
    return map;
  };
  VideoExportOptions opts;
  const std::string codec = JstringToStd(env, jCodec);
  if (!VideoCodecFromName(codec, &opts.codec)) {
    opts.codec = VideoCodec::H264;
  }
  opts.bitrate = bitrate;
  opts.fromUs = fromUs;
  opts.toUs = toUs;
  opts.maxSide = maxSide;
  opts.decodePolicy =
      sherpa_onnx::codec::ParsePolicy(JstringToStd(env, jDecodePolicy));
  opts.encodePolicy =
      sherpa_onnx::codec::ParsePolicy(JstringToStd(env, jEncodePolicy));

  const std::string audioSource = JstringToStd(env, jAudioSource);
  if (audioSource == "none") {
    opts.audioSource = ExportAudioSource::None;
  } else if (audioSource == "buffer") {
    auto pcm = sherpa_onnx::video::mix::BufferMixSource(JstringToStd(env, jAudioBufferId));
    if (!pcm.ok()) {
      return fail(pcm.status.errorCode.c_str(), pcm.status.errorMessage);
    }
    opts.audioSource = ExportAudioSource::Pcm;
    opts.audioPcm = std::move(pcm.value);
  } else if (audioSource == "mix") {
    // `jAudioBufferId` carries the mixer id for a mix.
    const std::string mixerId = JstringToStd(env, jAudioBufferId);
    auto mixer = sherpa_onnx::video::mix::MixRegistry::Instance().Get(mixerId);
    if (!mixer || !mixer->plan()) {
      return fail(sherpa_onnx::video::mix::kErrMixNotFound, "audio mixer " + mixerId);
    }
    opts.audioSource = ExportAudioSource::Pcm;
    opts.audioPcm = std::make_shared<sherpa_onnx::video::mix::MixPcmSource>(mixer->plan());
  } else {
    opts.audioSource = ExportAudioSource::Track;
  }

  if (jSegments != nullptr) {
    const jsize n = env->GetArrayLength(jSegments);
    std::vector<jlong> v(static_cast<size_t>(n));
    env->GetLongArrayRegion(jSegments, 0, n, v.data());
    // [fromUs, toUs, blankUs] per segment; blankUs > 0 is a blank.
    if (n % 3 != 0) {
      return fail(sherpa_onnx::video::kErrInvalidArgument, "segment array");
    }
    for (jsize i = 0; i + 2 < n; i += 3) {
      ExportRange r;
      r.fromUs = v[static_cast<size_t>(i)];
      r.toUs = v[static_cast<size_t>(i + 1)];
      r.blankUs = v[static_cast<size_t>(i + 2)];
      opts.segments.push_back(r);
    }
  }

  opts.framing = ReadDoubleArray(env, jFraming);

  if (jOverlayPaths != nullptr && jOverlayTimes != nullptr &&
      jOverlayRects != nullptr) {
    const jsize n = env->GetArrayLength(jOverlayPaths);
    if (env->GetArrayLength(jOverlayTimes) < n * 2 ||
        env->GetArrayLength(jOverlayRects) < n * 5) {
      return fail(sherpa_onnx::video::kErrInvalidArgument, "overlay arrays");
    }
    std::vector<jlong> times(static_cast<size_t>(n) * 2);
    std::vector<jdouble> rects(static_cast<size_t>(n) * 5);
    env->GetLongArrayRegion(jOverlayTimes, 0, n * 2, times.data());
    env->GetDoubleArrayRegion(jOverlayRects, 0, n * 5, rects.data());
    for (jsize i = 0; i < n; ++i) {
      auto jPath =
          static_cast<jstring>(env->GetObjectArrayElement(jOverlayPaths, i));
      ExportOverlaySpec s;
      s.imagePath = JstringToStd(env, jPath);
      env->DeleteLocalRef(jPath);
      s.fromUs = times[static_cast<size_t>(i) * 2];
      s.toUs = times[static_cast<size_t>(i) * 2 + 1];
      const jdouble* r = rects.data() + static_cast<size_t>(i) * 5;
      s.x = r[0];
      s.y = r[1];
      s.w = r[2];
      s.h = r[3];
      s.opacity = r[4];
      opts.overlays.push_back(std::move(s));
    }
  }

  opts.textsJson = JstringToUtf8(env, jTextsJson);
  opts.compositionJson = JstringToUtf8(env, jCompositionJson);

  if (jTextCodecs != nullptr && jTextCueCounts != nullptr &&
      jTextCueTimes != nullptr && jTextCueTexts != nullptr) {
    const jsize n = env->GetArrayLength(jTextCodecs);
    std::vector<jint> counts(static_cast<size_t>(n));
    env->GetIntArrayRegion(jTextCueCounts, 0, n, counts.data());
    const jsize totalCues = env->GetArrayLength(jTextCueTexts);
    std::vector<jlong> times(static_cast<size_t>(totalCues) * 2);
    if (env->GetArrayLength(jTextCueTimes) < totalCues * 2) {
      return fail(sherpa_onnx::video::kErrInvalidArgument, "text cue arrays");
    }
    env->GetLongArrayRegion(jTextCueTimes, 0, totalCues * 2, times.data());
    std::vector<jboolean> defaults(static_cast<size_t>(n), JNI_FALSE);
    if (jTextDefaults != nullptr) {
      env->GetBooleanArrayRegion(jTextDefaults, 0, n, defaults.data());
    }
    auto stringAt = [&](jobjectArray arr, jsize i) -> std::string {
      if (arr == nullptr) return std::string();
      auto js = static_cast<jstring>(env->GetObjectArrayElement(arr, i));
      std::string s = JstringToStd(env, js);
      env->DeleteLocalRef(js);
      return s;
    };
    jsize cue = 0;
    for (jsize i = 0; i < n; ++i) {
      sherpa_onnx::video::ExportTextTrackSpec t;
      if (!sherpa_onnx::video::ExportTextCodecFromName(stringAt(jTextCodecs, i),
                                                       &t.codec)) {
        return fail(sherpa_onnx::video::kErrInvalidArgument, "text track codec");
      }
      t.language = stringAt(jTextLanguages, i);
      t.title = stringAt(jTextTitles, i);
      t.isDefault = defaults[static_cast<size_t>(i)] == JNI_TRUE;
      for (jint k = 0; k < counts[static_cast<size_t>(i)] && cue < totalCues; ++k, ++cue) {
        sherpa_onnx::video::ExportTextCue c;
        c.fromUs = times[static_cast<size_t>(cue) * 2];
        c.toUs = times[static_cast<size_t>(cue) * 2 + 1];
        c.text = stringAt(jTextCueTexts, cue);
        t.cues.push_back(std::move(c));
      }
      opts.textTracks.push_back(std::move(t));
    }
  }

  std::atomic<bool>* cancel =
      cancelAddr != 0 ? reinterpret_cast<std::atomic<bool>*>(cancelAddr)
                      : nullptr;
  jmethodID progressMid = nullptr;
  jobject progressGlobal = nullptr;
  jstring phaseNames[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
  if (progress) {
    jclass cls = env->GetObjectClass(progress);
    progressMid =
        env->GetMethodID(cls, "onProgress", "(IJLjava/lang/String;)V");
    env->DeleteLocalRef(cls);
    if (env->ExceptionCheck()) {
      // A callback without the method (e.g. stripped by R8): export without progress.
      env->ExceptionClear();
      progressMid = nullptr;
      VIDEO_LOGW("export progress callback has no onProgress(IJString)");
    } else {
      progressGlobal = env->NewGlobalRef(progress);
      const ExportPhase phases[5] = {ExportPhase::Audio, ExportPhase::Video,
                                     ExportPhase::Finishing, ExportPhase::Paused,
                                     ExportPhase::Resumed};
      for (int i = 0; i < 5; ++i) {
        jstring local = env->NewStringUTF(ExportPhaseName(phases[i]));
        phaseNames[i] = static_cast<jstring>(env->NewGlobalRef(local));
        env->DeleteLocalRef(local);
      }
    }
  }
  auto st = VideoExportSession::Run(
      JstringToStd(env, jId), JstringToStd(env, jOutPath),
      JstringToStd(env, jFormat), opts, cancel,
      [&](int percent, int64_t encodedUs, ExportPhase phase) {
        if (progressGlobal == nullptr || progressMid == nullptr) {
          return;
        }
        const int pi = phase == ExportPhase::Audio     ? 0
                       : phase == ExportPhase::Video   ? 1
                       : phase == ExportPhase::Paused  ? 3
                       : phase == ExportPhase::Resumed ? 4
                                                       : 2;
        env->CallVoidMethod(progressGlobal, progressMid, percent,
                            static_cast<jlong>(encodedUs), phaseNames[pi]);
        if (env->ExceptionCheck()) {
          VIDEO_LOGW("export progress JNI exception percent=%d", percent);
          env->ExceptionDescribe();
          env->ExceptionClear();
        }
      });
  for (jstring s : phaseNames) {
    if (s) env->DeleteGlobalRef(s);
  }
  if (progressGlobal) {
    env->DeleteGlobalRef(progressGlobal);
  }
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    if (!st.codecReason.empty()) {
      PutString(env, map, put, "codecReason", st.codecReason);
    }
    return map;
  }
  PutString(env, map, put, "ok", "true");
  if (!opts.decoderDecision.provider.empty()) {
    PutString(env, map, put, "decoder",
              sherpa_onnx::codec::DecisionToJson(opts.decoderDecision));
  }
  if (!opts.encoderDecision.provider.empty()) {
    PutString(env, map, put, "encoder",
              sherpa_onnx::codec::DecisionToJson(opts.encoderDecision));
  }
  PutString(env, map, put, "report",
            sherpa_onnx::video::ExportReportToJson(opts.report));
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeProbeVideoFile(
    JNIEnv* env, jclass, jstring jPath) {
  using sherpa_onnx::video::ProbeVideoFile;
  using sherpa_onnx::video::VideoFileProbe;
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  VideoFileProbe probe;
  auto st = ProbeVideoFile(JstringToStd(env, jPath), &probe);
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  PutString(env, map, put, "inputFormatName", probe.inputFormatName);
  PutString(env, map, put, "codecName", probe.codecName);
  PutLong(env, map, put, "codedWidth", probe.codedWidth);
  PutLong(env, map, put, "codedHeight", probe.codedHeight);
  PutLong(env, map, put, "durationUs", probe.durationUs);
  PutLong(env, map, put, "isExact", probe.durationExact ? 1 : 0);
  PutLong(env, map, put, "displayWidth", probe.displayWidth);
  PutLong(env, map, put, "displayHeight", probe.displayHeight);
  PutLong(env, map, put, "rotation", probe.rotation);
  PutLong(env, map, put, "colourPrimaries", probe.color.primaries);
  PutLong(env, map, put, "colourTransfer", probe.color.transfer);
  PutLong(env, map, put, "colourMatrix", probe.color.matrix);
  PutLong(env, map, put, "colourRange", probe.color.range);
  PutString(env, map, put, "colourJson", sherpa_onnx::video::ProbeColourJson(probe));
  if (probe.audioCodecName && !probe.audioCodecName->empty()) {
    PutString(env, map, put, "audioCodecName", *probe.audioCodecName);
  }
  return map;
}

/**
 * exportVideoFrame (G5): the composited still at output time `ptsUs` of a
 * composition (segments `[from, to, blank]` triples or fromUs / toUs,
 * overlays, maxSide), rendered on the GPU into a new image buffer.
 */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeRenderVideoFrame(
    JNIEnv* env, jclass, jstring jId, jlong ptsUs, jlong fromUs, jlong toUs, jint maxSide,
    jstring jDecodePolicy, jlongArray jSegments, jobjectArray jOverlayPaths,
    jlongArray jOverlayTimes, jdoubleArray jOverlayRects, jstring jTextsJson,
    jdoubleArray jFraming, jstring jCompositionJson) {
  using sherpa_onnx::video::ExportOverlaySpec;
  using sherpa_onnx::video::ExportRange;
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  auto fail = [&](const char* code, const std::string& message) {
    PutString(env, map, put, "errorCode", code);
    PutString(env, map, put, "errorMessage", message);
    return map;
  };
  sherpa_onnx::video::VideoExportOptions opts;
  opts.fromUs = fromUs;
  opts.toUs = toUs;
  opts.maxSide = maxSide;
  opts.decodePolicy = sherpa_onnx::codec::ParsePolicy(JstringToStd(env, jDecodePolicy));
  if (jSegments != nullptr) {
    const jsize n = env->GetArrayLength(jSegments);
    if (n % 3 != 0) {
      return fail(sherpa_onnx::video::kErrInvalidArgument, "segment array");
    }
    std::vector<jlong> v(static_cast<size_t>(n));
    env->GetLongArrayRegion(jSegments, 0, n, v.data());
    for (jsize i = 0; i + 2 < n; i += 3) {
      ExportRange r;
      r.fromUs = v[static_cast<size_t>(i)];
      r.toUs = v[static_cast<size_t>(i + 1)];
      r.blankUs = v[static_cast<size_t>(i + 2)];
      opts.segments.push_back(r);
    }
  }
  opts.framing = ReadDoubleArray(env, jFraming);
  if (jOverlayPaths != nullptr && jOverlayTimes != nullptr && jOverlayRects != nullptr) {
    const jsize n = env->GetArrayLength(jOverlayPaths);
    if (env->GetArrayLength(jOverlayTimes) < n * 2 || env->GetArrayLength(jOverlayRects) < n * 5) {
      return fail(sherpa_onnx::video::kErrInvalidArgument, "overlay arrays");
    }
    std::vector<jlong> times(static_cast<size_t>(n) * 2);
    std::vector<jdouble> rects(static_cast<size_t>(n) * 5);
    env->GetLongArrayRegion(jOverlayTimes, 0, n * 2, times.data());
    env->GetDoubleArrayRegion(jOverlayRects, 0, n * 5, rects.data());
    for (jsize i = 0; i < n; ++i) {
      auto jPath = static_cast<jstring>(env->GetObjectArrayElement(jOverlayPaths, i));
      ExportOverlaySpec s;
      s.imagePath = JstringToStd(env, jPath);
      env->DeleteLocalRef(jPath);
      s.fromUs = times[static_cast<size_t>(i) * 2];
      s.toUs = times[static_cast<size_t>(i) * 2 + 1];
      const jdouble* r = rects.data() + static_cast<size_t>(i) * 5;
      s.x = r[0];
      s.y = r[1];
      s.w = r[2];
      s.h = r[3];
      s.opacity = r[4];
      opts.overlays.push_back(std::move(s));
    }
  }
  opts.textsJson = JstringToUtf8(env, jTextsJson);
  opts.compositionJson = JstringToUtf8(env, jCompositionJson);
  std::string imageId;
  auto st = sherpa_onnx::video::RenderGpuExportStill(JstringToStd(env, jId), ptsUs, opts, &imageId);
  if (!st.ok) {
    return fail(st.errorCode.c_str(), st.errorMessage);
  }
  PutString(env, map, put, "imageBufferId", imageId);
  if (!opts.decoderDecision.provider.empty()) {
    PutString(env, map, put, "decoder", sherpa_onnx::codec::DecisionToJson(opts.decoderDecision));
  }
  return map;
}

/**
 * getMaxConcurrentVideoDecoders (E24): the decoders of a stream the device
 * runs at once (`compose::DecoderBudget`), as JSON.
 */
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeGetMaxConcurrentVideoDecoders(
    JNIEnv* env, jclass, jstring jCodec, jint width, jint height, jdouble fps) {
  sherpa_onnx::video::compose::DecodeStream stream;
  stream.codec = JstringToStd(env, jCodec);
  if (stream.codec.empty()) stream.codec = "h264";
  stream.width = width > 0 ? width : 1280;
  stream.height = height > 0 ? height : 720;
  stream.fps = fps > 0 ? fps : 30;
  return env->NewStringUTF(sherpa_onnx::video::compose::DecoderCountJson(stream).c_str());
}

/**
 * getHdrExportSupport (E25): the export's encoder input decision for 10-bit
 * HEVC over the catalog's HEVC encoders (`FEATURE_HdrEditing` + Main10), JSON.
 */
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeGetHdrExportSupport(JNIEnv* env, jclass) {
  const auto s = sherpa_onnx::video::QueryHdrExportSupport(
      sherpa_onnx::video::HevcEncodeProviders(), nullptr, false);
  return env->NewStringUTF(sherpa_onnx::video::HdrExportSupportToJson(s).c_str());
}

/**
 * getExportOutputSize (E23): the size an export of `maxSide` and the framing
 * (canvas) has for the clip of the buffer.
 */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeGetExportOutputSize(
    JNIEnv* env, jclass, jstring jId, jint maxSide, jdoubleArray jFraming) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  int w = 0;
  int h = 0;
  auto st = sherpa_onnx::video::ComputeExportOutputSize(
      JstringToStd(env, jId), maxSide, ReadDoubleArray(env, jFraming), &w, &h);
  if (!st.ok) {
    PutString(env, map, put, "errorCode", st.errorCode);
    PutString(env, map, put, "errorMessage", st.errorMessage);
    return map;
  }
  PutLong(env, map, put, "width", w);
  PutLong(env, map, put, "height", h);
  return map;
}

/**
 * renderVideoThumbnails (G6): the composition's frames at `timesUs`, small, on
 * the GPU, into one image buffer. Returns JSON (the result or `errorCode`).
 */
JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_VideoBufferNative_nativeRenderVideoThumbnails(
    JNIEnv* env, jclass, jstring jId, jlongArray jTimes, jlong fromUs, jlong toUs, jint maxSide,
    jstring jDecodePolicy, jlongArray jSegments, jdoubleArray jFraming,
    jstring jCompositionJson) {
  using sherpa_onnx::video::ExportRange;
  auto fail = [&](const std::string& code, const std::string& message) {
    std::string m;
    for (char c : message) m += (c == '"' || c == '\\') ? ' ' : c;
    return env->NewStringUTF(("{\"errorCode\":\"" + code + "\",\"errorMessage\":\"" + m + "\"}").c_str());
  };
  sherpa_onnx::video::VideoExportOptions opts;
  opts.fromUs = fromUs;
  opts.toUs = toUs;
  opts.maxSide = maxSide;
  opts.decodePolicy = sherpa_onnx::codec::ParsePolicy(JstringToStd(env, jDecodePolicy));
  if (jSegments != nullptr) {
    const jsize n = env->GetArrayLength(jSegments);
    if (n % 3 != 0) return fail(sherpa_onnx::video::kErrInvalidArgument, "segment array");
    std::vector<jlong> v(static_cast<size_t>(n));
    env->GetLongArrayRegion(jSegments, 0, n, v.data());
    for (jsize i = 0; i + 2 < n; i += 3) {
      ExportRange r;
      r.fromUs = v[static_cast<size_t>(i)];
      r.toUs = v[static_cast<size_t>(i + 1)];
      r.blankUs = v[static_cast<size_t>(i + 2)];
      opts.segments.push_back(r);
    }
  }
  opts.framing = ReadDoubleArray(env, jFraming);
  opts.compositionJson = JstringToUtf8(env, jCompositionJson);
  std::vector<int64_t> times;
  if (jTimes != nullptr) {
    const jsize n = env->GetArrayLength(jTimes);
    std::vector<jlong> v(static_cast<size_t>(n));
    env->GetLongArrayRegion(jTimes, 0, n, v.data());
    times.assign(v.begin(), v.end());
  }
  sherpa_onnx::video::GpuThumbnails th;
  auto st = sherpa_onnx::video::RenderGpuThumbnails(JstringToStd(env, jId), times, opts, &th);
  if (!st.ok) return fail(st.errorCode, st.errorMessage);
  std::string j = "{\"imageBufferId\":\"" + th.imageBufferId +
                  "\",\"width\":" + std::to_string(th.width) +
                  ",\"height\":" + std::to_string(th.height) + ",\"renderer\":\"" + th.renderer +
                  "\",\"decodePath\":\"" + th.decodePath + "\",\"ms\":" +
                  std::to_string(static_cast<int64_t>(th.ms)) + ",\"frames\":[";
  for (size_t i = 0; i < th.outPtsUs.size(); ++i) {
    if (i) j += ",";
    j += "{\"outPtsUs\":" + std::to_string(th.outPtsUs[i]) +
         ",\"sourceFrameIndex\":" + std::to_string(th.sourceFrames[i]) +
         ",\"sourcePtsUs\":" + std::to_string(th.sourcePtsUs[i]) + "}";
  }
  j += "]}";
  return env->NewStringUTF(j.c_str());
}

}  // extern "C"
