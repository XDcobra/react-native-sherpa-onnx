/**
 * audio_encode_jni.cpp — JNI bridge for AudioEncodeSession.
 *
 * Exposes create/feedChunk/finish/release as static methods called from
 * SherpaOnnxModule.kt companion object.
 */
#include <jni.h>
#include "jni/jni_utf8.h"
#include <string>
#include <atomic>

#include "AudioEncodeSession.h"
#include "../../common/SoError.h"
#include "../jni_coded.h"

/** Last error from AudioEncodeSession::create (for diagnostics when create returns 0). */
static thread_local std::string g_lastEncodeSessionCreateError;
static thread_local std::string g_lastEncodeSessionCreateErrorCode;

#define LOG_TAG "AudioEncodeJNI"
#include <android/log.h>
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

extern "C" {

/**
 * Create an AudioEncodeSession. Returns the session pointer as jlong (0 on error).
 * cancelFlagPtr must point to a valid std::atomic<bool> that outlives the session.
 */
JNIEXPORT jlong JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionCreate(
    JNIEnv* env,
    jclass /* clazz */,
    jstring outputPath,
    jstring format,
    jint inputSampleRate,
    jint inputChannelCount,
    jint outputSampleRateHz,
    jint bitrate,
    jint quality,
    jlong totalFramesEstimate,
    jlong cancelFlagPtr)
{
    g_lastEncodeSessionCreateError.clear();
    g_lastEncodeSessionCreateErrorCode.clear();

    if (!outputPath || !format) {
        LOGE("nativeEncodeSessionCreate: null outputPath or format");
        g_lastEncodeSessionCreateError = "null outputPath or format";
        g_lastEncodeSessionCreateErrorCode = "AUDIO_SAVE_ENCODE_FAILED";
        return 0;
    }

    const char* outPathC = env->GetStringUTFChars(outputPath, nullptr);
    const char* fmtC = env->GetStringUTFChars(format, nullptr);
    if (!outPathC || !fmtC) {
        g_lastEncodeSessionCreateError = "GetStringUTFChars failed";
        g_lastEncodeSessionCreateErrorCode = "AUDIO_SAVE_ENCODE_FAILED";
        if (outPathC) env->ReleaseStringUTFChars(outputPath, outPathC);
        if (fmtC) env->ReleaseStringUTFChars(format, fmtC);
        return 0;
    }

    sherpa::AudioEncodeConfig config{};
    config.outputPath = outPathC;
    config.formatHint = fmtC;
    config.inputSampleRate = (int)inputSampleRate;
    config.inputChannelCount = (int)inputChannelCount;
    config.outputSampleRateHz = (int)outputSampleRateHz;
    config.bitrate = (int)bitrate;
    config.quality = (int)quality;

    auto* cancelFlag = reinterpret_cast<std::atomic<bool>*>(cancelFlagPtr);

    std::string errorOut;
    std::string errorCode;
    auto session = sherpa::AudioEncodeSession::create(
        config,
        (int64_t)totalFramesEstimate,
        nullptr, // progress callback managed at Kotlin level
        *cancelFlag,
        errorOut,
        errorCode
    );

    env->ReleaseStringUTFChars(outputPath, outPathC);
    env->ReleaseStringUTFChars(format, fmtC);

    if (!session) {
        // The inner ENCODE_* code stays in the message as a diagnostic; the public code is
        // chosen by the caller.
        g_lastEncodeSessionCreateError =
            errorCode.rfind("ENCODE_", 0) == 0 ? errorCode + ": " + errorOut : errorOut;
        g_lastEncodeSessionCreateErrorCode = errorCode;
        LOGE("nativeEncodeSessionCreate failed: %s", errorOut.c_str());
        return 0;
    }

    return reinterpret_cast<jlong>(session.release());
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionLastCreateError(
    JNIEnv* env,
    jclass /* clazz */)
{
    return sherpaonnx::NewJStringUtf8(env, g_lastEncodeSessionCreateError);
}

JNIEXPORT jstring JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionLastCreateErrorCode(
    JNIEnv* env,
    jclass /* clazz */)
{
    return sherpaonnx::NewJStringUtf8(env, g_lastEncodeSessionCreateErrorCode);
}

/**
 * Feed a chunk of float32 samples. A failure throws a coded NativeCodedException
 * (AUDIO_SAVE_CANCELLED or AUDIO_SAVE_ENCODE_FAILED).
 */
JNIEXPORT void JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionFeedChunk(
    JNIEnv* env,
    jclass /* clazz */,
    jlong sessionPtr,
    jfloatArray samples,
    jint frameCount)
{
    if (!sessionPtr || !samples) {
        sherpaonnx::JniThrowCoded(env, "AUDIO_SAVE_ENCODE_FAILED", "null session or samples");
        return;
    }

    auto* session = reinterpret_cast<sherpa::AudioEncodeSession*>(sessionPtr);
    jfloat* ptr = env->GetFloatArrayElements(samples, nullptr);
    if (!ptr) {
        sherpaonnx::JniThrowCoded(env, "AUDIO_SAVE_ENCODE_FAILED", "Failed to get float array");
        return;
    }

    std::string err = session->feedChunk(ptr, (int)frameCount);
    std::string code = session->lastErrorCode();

    env->ReleaseFloatArrayElements(samples, ptr, JNI_ABORT);
    if (!err.empty()) {
        // A cancelled feed is AUDIO_SAVE_CANCELLED; other feed failures are AUDIO_SAVE_ENCODE_FAILED.
        // The inner ENCODE_* code stays in the message as a diagnostic.
        const bool cancelled = code == "ENCODE_CANCELLED";
        const char* pub = cancelled ? "AUDIO_SAVE_CANCELLED" : "AUDIO_SAVE_ENCODE_FAILED";
        const std::string text =
            (!cancelled && code.rfind("ENCODE_", 0) == 0) ? code + ": " + err : err;
        sherpaonnx::JniThrowCoded(env, pub, text);
    }
}

/**
 * Flush encoder and close output file. A failure throws AUDIO_SAVE_ENCODE_FAILED.
 */
JNIEXPORT void JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionFinish(
    JNIEnv* env,
    jclass /* clazz */,
    jlong sessionPtr)
{
    if (!sessionPtr) {
        sherpaonnx::JniThrowCoded(env, "AUDIO_SAVE_ENCODE_FAILED", "null session");
        return;
    }

    auto* session = reinterpret_cast<sherpa::AudioEncodeSession*>(sessionPtr);
    std::string err = session->finish();
    if (!err.empty()) {
        const std::string code = session->lastErrorCode();
        const std::string text = code.rfind("ENCODE_", 0) == 0 ? code + ": " + err : err;
        sherpaonnx::JniThrowCoded(env, "AUDIO_SAVE_ENCODE_FAILED", text);
    }
}

/**
 * Release the session. Idempotent.
 */
JNIEXPORT void JNICALL
Java_com_sherpaonnx_SherpaOnnxModule_nativeEncodeSessionRelease(
    JNIEnv* /* env */,
    jclass /* clazz */,
    jlong sessionPtr)
{
    if (sessionPtr) {
        delete reinterpret_cast<sherpa::AudioEncodeSession*>(sessionPtr);
    }
}

}  // extern "C"
