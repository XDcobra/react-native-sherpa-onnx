#include "VideoLog.h"
#include "jni/jni_utf8.h"
#include "VideoRegistry.h"
#include "codec/CodecTypes.h"
#include "preview/PreviewOptions.h"
#include "preview/PreviewPlayer.h"
#include "preview/PreviewTime.h"

#ifdef __ANDROID__
#include "platform/android/JniAudioTrackRenderer.h"
#include <android/native_window_jni.h>
#endif

#include <jni.h>

#include <cstdlib>
#include <memory>
#include <string>

using sherpa_onnx::video::VideoKind;
using sherpa_onnx::video::VideoRegistry;
using sherpa_onnx::video::preview::AudioDecision;
using sherpa_onnx::video::preview::PreviewInput;
using sherpa_onnx::video::preview::PreviewInputKind;
using sherpa_onnx::video::preview::PreviewPlayer;
using sherpa_onnx::video::preview::ParsePreviewCreateOptions;
using sherpa_onnx::video::preview::PreviewPlayerOptions;
using sherpa_onnx::video::preview::PreviewSeekOutcome;
using sherpa_onnx::video::preview::SeekDone;
using sherpa_onnx::video::preview::UsFromMs;
using sherpa_onnx::video::preview::PreviewRegistry;
using sherpa_onnx::video::preview::PreviewStateName;
using sherpa_onnx::video::SeekMode;

#define TAG "SherpaOnnx:video.preview"
#if defined(__ANDROID__)
#include <android/log.h>
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, TAG, __VA_ARGS__)
#else
#define LOGI(...) ((void)0)
#endif

namespace {

JavaVM* gVm = nullptr;
jclass gVideoServiceClass = nullptr;
jmethodID gEmitMid = nullptr;
// VideoPreviewService.onSeekSettled: a seek command's promise settles when the
// seek ends (on the thread that shows its frame), not when it is posted.
jclass gPreviewServiceClass = nullptr;
jmethodID gSeekSettledMid = nullptr;

std::string JstringToStd(JNIEnv* env, jstring value) {
  if (!value) return {};
  const char* chars = env->GetStringUTFChars(value, nullptr);
  if (!chars) return {};
  std::string out(chars);
  env->ReleaseStringUTFChars(value, chars);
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

void EnsureSink(JNIEnv* env) {
  env->GetJavaVM(&gVm);
  if (gVideoServiceClass == nullptr) {
    jclass cls = env->FindClass("com/sherpaonnx/video/VideoBufferService");
    if (cls == nullptr) return;
    gVideoServiceClass = static_cast<jclass>(env->NewGlobalRef(cls));
    env->DeleteLocalRef(cls);
    gEmitMid = env->GetStaticMethodID(
        gVideoServiceClass, "emitNative",
        "(Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;Ljava/lang/String;)V");
  }
  if (gPreviewServiceClass == nullptr) {
    jclass cls = env->FindClass("com/sherpaonnx/video/preview/VideoPreviewService");
    if (cls != nullptr) {
      gPreviewServiceClass = static_cast<jclass>(env->NewGlobalRef(cls));
      env->DeleteLocalRef(cls);
      gSeekSettledMid = env->GetStaticMethodID(
          gPreviewServiceClass, "onSeekSettled",
          "(Ljava/lang/String;Ljava/lang/String;JJLjava/lang/String;Ljava/lang/String;)V");
    }
    if (env->ExceptionCheck()) env->ExceptionClear();
  }
  PreviewRegistry::Instance().SetEventSink(
      [](const std::string& type, const std::string& playerId,
         const std::string& json) {
        if (gVm == nullptr || gVideoServiceClass == nullptr ||
            gEmitMid == nullptr) {
          return;
        }
        bool attached = false;
        JNIEnv* je = EnvOrAttach(&attached);
        if (je == nullptr) return;
        jstring jn = je->NewStringUTF("SherpaOnnxVideoPreviewEvent");
        jstring jt = sherpaonnx::NewJStringUtf8(je, type);
        jstring jb = sherpaonnx::NewJStringUtf8(je, playerId);
        jstring jp = sherpaonnx::NewJStringUtf8(je, json);
        je->CallStaticVoidMethod(gVideoServiceClass, gEmitMid, jn, jt, jb, jp);
        je->DeleteLocalRef(jn);
        je->DeleteLocalRef(jt);
        je->DeleteLocalRef(jb);
        je->DeleteLocalRef(jp);
        if (attached) gVm->DetachCurrentThread();
      });
}

SeekMode ParseMode(const std::string& m) {
  if (m == "keyframe") return SeekMode::Keyframe;
  if (m == "closestKeyframe") return SeekMode::ClosestKeyframe;
  return SeekMode::Accurate;
}

std::shared_ptr<PreviewPlayer> Player(JNIEnv* env, jstring jId) {
  return PreviewRegistry::Instance().Get(JstringToStd(env, jId));
}

jobject ErrorMap(JNIEnv* env, const char* code, const char* msg) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  PutString(env, map, put, "errorCode", code);
  PutString(env, map, put, "message", msg);
  return map;
}

/** Settles the Kotlin promise stored under `requestId` (any thread). */
SeekDone SeekSettler(std::string requestId) {
  return [requestId](const PreviewSeekOutcome& o) {
    if (gVm == nullptr || gPreviewServiceClass == nullptr ||
        gSeekSettledMid == nullptr) {
      return;
    }
    bool attached = false;
    JNIEnv* je = EnvOrAttach(&attached);
    if (je == nullptr) return;
    jstring jr = sherpaonnx::NewJStringUtf8(je, requestId);
    jstring js = je->NewStringUTF(o.status.ok ? o.result : "");
    jstring jc = sherpaonnx::NewJStringUtf8(je, o.status.ok ? "" : o.status.errorCode);
    jstring jm = sherpaonnx::NewJStringUtf8(je, o.status.ok ? "" : o.status.errorMessage);
    je->CallStaticVoidMethod(gPreviewServiceClass, gSeekSettledMid, jr, js,
                             static_cast<jlong>(o.requestedUs),
                             static_cast<jlong>(o.actualUs), jc, jm);
    if (je->ExceptionCheck()) je->ExceptionClear();
    je->DeleteLocalRef(jr);
    je->DeleteLocalRef(js);
    je->DeleteLocalRef(jc);
    je->DeleteLocalRef(jm);
    if (attached) gVm->DetachCurrentThread();
  };
}

/** The command was taken: its result comes through onSeekSettled. */
jobject AcceptedMap(JNIEnv* env) {
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  PutString(env, map, put, "ok", "true");
  return map;
}

}  // namespace

extern "C" {

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeCreate(
    JNIEnv* env, jclass, jstring jBufferId, jstring jOptionsJson) {
  EnsureSink(env);
  const std::string bufferId = JstringToStd(env, jBufferId);
  const std::string opt = JstringToStd(env, jOptionsJson);
  auto entry = VideoRegistry::Instance().Get(bufferId);
  if (!entry) {
    return ErrorMap(env, "VIDEO_BUFFER_NOT_FOUND", "buffer not found");
  }
  auto info = entry->Info();
  PreviewPlayerOptions popts = ParsePreviewCreateOptions(opt, info);
  if (popts.controller.audioRequired &&
      popts.audioDecision != AudioDecision::Track) {
    return ErrorMap(env, "VIDEO_PREVIEW_AUDIO_UNSUPPORTED",
                    "audio required but not playable");
  }
  auto player = PreviewRegistry::Instance().Create(entry, popts);
  PreviewInput prep;
  prep.kind = PreviewInputKind::Prepare;
  player->Post(prep, 0);
  PreviewInput prepared;
  prepared.kind = PreviewInputKind::Prepared;
  player->Post(prepared, 0);
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  PutString(env, map, put, "snapshotJson", player->SnapshotJson());
  PutString(env, map, put, "playerId", player->id());
  PutString(env, map, put, "bufferId", bufferId);
  PutString(env, map, put, "audioPlayable",
            popts.audioDecision == AudioDecision::Track ? "true" : "false");
  if (info.audio) {
    PutString(env, map, put, "audioSampleRate",
              std::to_string(info.audio->sampleRate));
    PutString(env, map, put, "audioChannels",
              std::to_string(info.audio->channels));
  }
  LOGI("video.preview create id=%s buf=%s audio=%d", player->id().c_str(),
       bufferId.c_str(), static_cast<int>(popts.audioDecision));
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeCommand(
    JNIEnv* env, jclass, jstring jId, jstring jCmd, jstring jArg) {
  auto p = Player(env, jId);
  if (!p) return ErrorMap(env, "VIDEO_PREVIEW_NOT_FOUND", "player not found");
  const std::string cmd = JstringToStd(env, jCmd);
  const std::string arg = JstringToStd(env, jArg);
  if (cmd == "audioInterrupted") {
    p->AudioInterrupted(arg.empty() ? "focusLoss" : arg);
    jmethodID put = nullptr;
    jobject map = NewHashMap(env, &put);
    PutString(env, map, put, "ok", "true");
    PutString(env, map, put, "snapshotJson", p->SnapshotJson());
    return map;
  }
  PreviewInput in;
  if (cmd == "play") {
    in.kind = PreviewInputKind::Play;
  } else if (cmd == "pause") {
    in.kind = PreviewInputKind::Pause;
  } else if (cmd == "background") {
    in.kind = PreviewInputKind::AppBackground;
  } else {
    return ErrorMap(env, "VIDEO_PREVIEW_INVALID_ARGUMENT", "unknown command");
  }
  auto r = p->Post(in, p->state().positionUs);
  if (!r.status.ok) {
    return ErrorMap(env, r.status.errorCode.c_str(),
                    r.status.errorMessage.c_str());
  }
  jmethodID put = nullptr;
  jobject map = NewHashMap(env, &put);
  PutString(env, map, put, "ok", "true");
  PutString(env, map, put, "snapshotJson", p->SnapshotJson());
  return map;
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSeek(
    JNIEnv* env, jclass, jstring jId, jdouble positionMs, jstring jMode,
    jboolean relative, jstring jRequestId) {
  auto p = Player(env, jId);
  if (!p) return ErrorMap(env, "VIDEO_PREVIEW_NOT_FOUND", "player not found");
  const SeekMode mode = ParseMode(JstringToStd(env, jMode));
  // Fractional milliseconds from JS, rounded once to µs (as on iOS).
  const int64_t tUs = UsFromMs(positionMs);
  SeekDone done = SeekSettler(JstringToStd(env, jRequestId));
  const PreviewSeekOutcome o = relative == JNI_TRUE
                                   ? p->SeekBy(tUs, mode, std::move(done))
                                   : p->SeekTo(tUs, mode, std::move(done));
  if (!o.status.ok) {
    return ErrorMap(env, o.status.errorCode.c_str(),
                    o.status.errorMessage.c_str());
  }
  return AcceptedMap(env);
}

/** `stepFrame` (arg "1" / "-1") and `seekToLiveEdge`, settled like a seek. */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSeekCommand(
    JNIEnv* env, jclass, jstring jId, jstring jCmd, jstring jArg,
    jstring jRequestId) {
  auto p = Player(env, jId);
  if (!p) return ErrorMap(env, "VIDEO_PREVIEW_NOT_FOUND", "player not found");
  const std::string cmd = JstringToStd(env, jCmd);
  const std::string arg = JstringToStd(env, jArg);
  SeekDone done = SeekSettler(JstringToStd(env, jRequestId));
  PreviewSeekOutcome o;
  if (cmd == "stepFrame") {
    o = p->StepFrame(arg == "-1" ? -1 : 1, std::move(done));
  } else if (cmd == "seekToLiveEdge") {
    o = p->SeekToLiveEdge(std::move(done));
  } else {
    return ErrorMap(env, "VIDEO_PREVIEW_INVALID_ARGUMENT", "unknown command");
  }
  if (!o.status.ok) {
    return ErrorMap(env, o.status.errorCode.c_str(),
                    o.status.errorMessage.c_str());
  }
  return AcceptedMap(env);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSetVolume(
    JNIEnv* env, jclass, jstring jId, jfloat volume) {
  auto p = Player(env, jId);
  if (p) p->SetVolume(volume);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSetMuted(
    JNIEnv* env, jclass, jstring jId, jboolean muted) {
  auto p = Player(env, jId);
  if (p) p->SetMuted(muted == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSetLoop(
    JNIEnv* env, jclass, jstring jId, jboolean loop) {
  auto p = Player(env, jId);
  if (p) p->SetLoop(loop == JNI_TRUE);
}

#ifdef SHERPA_ONNX_TEST_FAULTS
// Fault injection for the example app's device checks, compiled only with the
// gradle property sherpaOnnxTestFaults=true (android/src/testFaults): a
// consumer build has no such entry point. False when there is no such player.
JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_testfaults_SherpaOnnxTestFaultsNative_nativeFailAudioOutput(
    JNIEnv* env, jclass, jstring jId, jdouble afterMs) {
  auto p = Player(env, jId);
  if (!p) return JNI_FALSE;
  p->FailAudioOutputAfter(static_cast<int64_t>(afterMs));
  return JNI_TRUE;
}
#endif

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSnapshot(
    JNIEnv* env, jclass, jstring jId) {
  auto p = Player(env, jId);
  if (!p) return env->NewStringUTF("{\"errorCode\":\"VIDEO_PREVIEW_NOT_FOUND\"}");
  return sherpaonnx::NewJStringUtf8(env, p->SnapshotJson());
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeRelease(
    JNIEnv* env, jclass, jstring jId) {
  return PreviewRegistry::Instance().Release(JstringToStd(env, jId)) ? JNI_TRUE
                                                                     : JNI_FALSE;
}

#ifdef __ANDROID__
JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeAttachSurface(
    JNIEnv* env, jclass, jstring jId, jobject surface, jdouble refreshHz) {
  auto p = Player(env, jId);
  if (!p || surface == nullptr) return;
  ANativeWindow* win = ANativeWindow_fromSurface(env, surface);
  if (win == nullptr) return;
  (void)p->AttachSurface(win, refreshHz);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeDetachSurface(
    JNIEnv* env, jclass, jstring jId) {
  auto p = Player(env, jId);
  if (p) p->DetachSurface();
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeSetRefreshRate(
    JNIEnv* env, jclass, jstring jId, jdouble hz) {
  auto p = Player(env, jId);
  if (p) p->SetRefreshHz(hz);
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeBindAudioTrack(
    JNIEnv* env, jclass, jstring jId, jobject track) {
  auto p = Player(env, jId);
  if (!p || track == nullptr) return;
  auto r = std::make_unique<sherpa_onnx::video::preview::JniAudioTrackRenderer>();
  r->Bind(env, track);
  p->TakeAudioRenderer(std::move(r));
}

JNIEXPORT void JNICALL
Java_com_sherpaonnx_video_preview_VideoPreviewNative_nativeAppLifecycle(
    JNIEnv*, jclass, jboolean background) {
  if (background != JNI_TRUE) return;
  PreviewRegistry::Instance().NotifyAppBackground();
}
#endif

}  // extern "C"
