#include <jni.h>
#include "jni/jni_utf8.h"

#include <string>
#include <vector>

#include "reader/ReaderBridge.h"
#include "reader/ReaderFileHash.h"

namespace {

std::vector<std::string> StdStrings(JNIEnv* env, jobjectArray arr) {
  std::vector<std::string> out;
  if (!arr) return out;
  const jsize n = env->GetArrayLength(arr);
  out.reserve(n);
  for (jsize i = 0; i < n; ++i) {
    auto js = static_cast<jstring>(env->GetObjectArrayElement(arr, i));
    out.push_back(sherpaonnx::JStringToUtf8(env, js));
    env->DeleteLocalRef(js);
  }
  return out;
}

/** Success: [json, "", "ok"]. Failure: [code, message, "err"]. Empty code is not used. */
jobjectArray Result(JNIEnv* env, bool ok, const std::string& json,
                    const sherpa_onnx::reader::ReaderError& err) {
  jclass strCls = env->FindClass("java/lang/String");
  jobjectArray out = env->NewObjectArray(3, strCls, nullptr);
  env->DeleteLocalRef(strCls);
  jstring a = sherpaonnx::NewJStringUtf8(env, ok ? json : (err.code.empty() ? "READER_INVALID_ARGUMENT" : err.code));
  jstring b = sherpaonnx::NewJStringUtf8(env, ok ? std::string() : err.message);
  jstring c = sherpaonnx::NewJStringUtf8(env, ok ? "ok" : "err");
  env->SetObjectArrayElement(out, 2, c);
  env->DeleteLocalRef(c);
  env->SetObjectArrayElement(out, 0, a);
  env->SetObjectArrayElement(out, 1, b);
  env->DeleteLocalRef(a);
  env->DeleteLocalRef(b);
  return out;
}

}  // namespace

extern "C" {

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeSha256OfSource(JNIEnv* env, jclass, jstring path,
                                                             jint fd) {
  sherpa_onnx::fileio::SeekableSource src;
  src.path = sherpaonnx::JStringToUtf8(env, path);
  src.fd = fd;
  std::string hex;
  std::string msg;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::Sha256HexOfSource(src, &hex, &msg);
  if (!ok) {
    err.code = "READER_INVALID_ARGUMENT";
    err.message = msg;
  }
  return Result(env, ok, hex, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeCreateDocument(JNIEnv* env, jclass, jstring textId,
                                                             jstring imageId, jstring key) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeCreateDocument(sherpaonnx::JStringToUtf8(env, textId), sherpaonnx::JStringToUtf8(env, imageId),
                                                           sherpaonnx::JStringToUtf8(env, key), &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeCreatePagesDocument(JNIEnv* env, jclass,
                                                                  jstring imageId, jstring key) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeCreatePagesDocument(sherpaonnx::JStringToUtf8(env, imageId), sherpaonnx::JStringToUtf8(env, key),
                                                                &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeAttachPageText(JNIEnv* env, jclass, jstring docId,
                                                             jstring textId) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeAttachPageText(sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, textId),
                                                           &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeGetPages(JNIEnv* env, jclass, jstring docId) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeGetPages(sherpaonnx::JStringToUtf8(env, docId), &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeInsertSection(
    JNIEnv* env, jclass, jstring docId, jstring after, jstring sectionId, jstring title,
    jobjectArray keys, jobjectArray types, jobjectArray texts, jintArray levels) {
  std::vector<int> lv;
  if (levels) {
    const jsize n = env->GetArrayLength(levels);
    lv.resize(n);
    env->GetIntArrayRegion(levels, 0, n, lv.data());
  }
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeInsertSection(
      sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, after), sherpaonnx::JStringToUtf8(env, sectionId), sherpaonnx::JStringToUtf8(env, title),
      StdStrings(env, keys), StdStrings(env, types), StdStrings(env, texts), lv, &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeRemoveSection(JNIEnv* env, jclass, jstring docId,
                                                            jstring sectionId) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeRemoveSection(sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, sectionId),
                                                          &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeGetBlocks(JNIEnv* env, jclass, jstring docId,
                                                        jint start, jint max,
                                                        jboolean includeText) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeGetBlocks(sherpaonnx::JStringToUtf8(env, docId), start, max,
                                                      includeText == JNI_TRUE, &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeFindBlockByHash(JNIEnv* env, jclass,
                                                              jstring docId, jstring hash,
                                                              jstring hint) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeFindBlockByHash(sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, hash),
                                                            sherpaonnx::JStringToUtf8(env, hint), &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeMapTextRanges(JNIEnv* env, jclass, jstring docId,
                                                            jintArray utf16Starts, jintArray utf16Ends,
                                                            jstring sliceId) {
  auto read = [env](jintArray a) {
    std::vector<int> v;
    if (a) {
      v.resize(env->GetArrayLength(a));
      env->GetIntArrayRegion(a, 0, static_cast<jsize>(v.size()), v.data());
    }
    return v;
  };
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeMapTextRanges(sherpaonnx::JStringToUtf8(env, docId), read(utf16Starts),
                                                          read(utf16Ends), sherpaonnx::JStringToUtf8(env, sliceId), &json,
                                                          &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeCreateTextSlice(JNIEnv* env, jclass, jstring docId,
                                                              jstring fromBlockId, jint fromOffset,
                                                              jstring toBlockId, jint maxLength) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeCreateTextSlice(
      sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, fromBlockId), fromOffset, sherpaonnx::JStringToUtf8(env, toBlockId), maxLength, &json,
      &err);
  return Result(env, ok, json, err);
}

/** Object[]: sidecar bytes (byte[] or null), pages (Integer), errorCode, errorMessage. */
JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeEncodeRecognition(JNIEnv* env, jclass,
                                                                jstring docId, jstring modelId) {
  std::vector<uint8_t> bytes;
  int pages = 0;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeEncodeRecognition(sherpaonnx::JStringToUtf8(env, docId), sherpaonnx::JStringToUtf8(env, modelId),
                                                              &bytes, &pages, &err);
  jclass objCls = env->FindClass("java/lang/Object");
  jobjectArray out = env->NewObjectArray(4, objCls, nullptr);
  if (ok) {
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(bytes.size()));
    if (!bytes.empty()) {
      env->SetByteArrayRegion(arr, 0, static_cast<jsize>(bytes.size()),
                              reinterpret_cast<const jbyte*>(bytes.data()));
    }
    env->SetObjectArrayElement(out, 0, arr);
    env->DeleteLocalRef(arr);
  }
  jclass intCls = env->FindClass("java/lang/Integer");
  jmethodID valueOf = env->GetStaticMethodID(intCls, "valueOf", "(I)Ljava/lang/Integer;");
  jobject boxed = env->CallStaticObjectMethod(intCls, valueOf, static_cast<jint>(pages));
  env->SetObjectArrayElement(out, 1, boxed);
  env->DeleteLocalRef(boxed);
  if (!ok) {
    jstring code = sherpaonnx::NewJStringUtf8(env, err.code);
    jstring msg = sherpaonnx::NewJStringUtf8(env, err.message);
    env->SetObjectArrayElement(out, 2, code);
    env->SetObjectArrayElement(out, 3, msg);
    env->DeleteLocalRef(code);
    env->DeleteLocalRef(msg);
  }
  env->DeleteLocalRef(intCls);
  env->DeleteLocalRef(objCls);
  return out;
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeLoadRecognition(JNIEnv* env, jclass, jstring docId,
                                                              jbyteArray data, jstring modelId) {
  std::vector<uint8_t> bytes;
  if (data) {
    bytes.resize(static_cast<size_t>(env->GetArrayLength(data)));
    if (!bytes.empty()) {
      env->GetByteArrayRegion(data, 0, static_cast<jsize>(bytes.size()),
                              reinterpret_cast<jbyte*>(bytes.data()));
    }
  }
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeLoadRecognition(
      sherpaonnx::JStringToUtf8(env, docId), bytes.data(), bytes.size(), sherpaonnx::JStringToUtf8(env, modelId), &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeGetToc(JNIEnv* env, jclass, jstring docId) {
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeGetToc(sherpaonnx::JStringToUtf8(env, docId), &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jobjectArray JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeGetSentences(JNIEnv* env, jclass, jstring docId,
                                                           jobjectArray blockIds) {
  std::vector<std::string> ids;
  const jsize n = blockIds ? env->GetArrayLength(blockIds) : 0;
  ids.reserve(static_cast<size_t>(n));
  for (jsize i = 0; i < n; ++i) {
    auto* js = static_cast<jstring>(env->GetObjectArrayElement(blockIds, i));
    ids.push_back(sherpaonnx::JStringToUtf8(env, js));
    if (js) env->DeleteLocalRef(js);
  }
  std::string json;
  sherpa_onnx::reader::ReaderError err;
  const bool ok = sherpa_onnx::reader::BridgeGetSentences(sherpaonnx::JStringToUtf8(env, docId), ids, &json, &err);
  return Result(env, ok, json, err);
}

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_reader_ReaderNative_nativeReleaseDocument(JNIEnv* env, jclass,
                                                              jstring docId) {
  return sherpa_onnx::reader::BridgeReleaseDocument(sherpaonnx::JStringToUtf8(env, docId)) ? JNI_TRUE : JNI_FALSE;
}

}  // extern "C"
