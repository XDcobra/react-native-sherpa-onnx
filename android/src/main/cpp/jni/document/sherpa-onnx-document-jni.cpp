#include <jni.h>
#include "jni/jni_utf8.h"

#include <string>
#include <vector>

#include "document/DocStructureJsValue.h"

#include "DocImagePopulate.h"
#include "DocTextPopulate.h"
#include "DocumentExtractor.h"
#include "ImageMmapThreshold.h"
#include "ImageRegistry.h"
#include "jni/jni_result.h"

namespace {

using so::Value;

Value Status(bool ok, const std::string& code = {}, const std::string& message = {}) {
  auto out = Value::MakeMap();
  out.Set("ok", Value::Bool(ok));
  if (!code.empty()) out.Set("errorCode", Value::String(code));
  if (!message.empty()) out.Set("errorMessage", Value::String(message));
  return out;
}

Value SectionList(const std::vector<sherpa_onnx::document::DocSection>& sections) {
  auto out = Value::MakeArray();
  out.Reserve(sections.size());
  for (const auto& s : sections) {
    auto item = Value::MakeMap();
    item.Set("sectionIndex", Value::Int(s.section_index));
    if (!s.href.empty()) item.Set("href", Value::String(s.href));
    item.Set("kind", Value::String(s.kind));
    out.Push(std::move(item));
  }
  return out;
}

bool BindProgress(JNIEnv* env, jobject listener, sherpa_onnx::document::ExtractOptions* opt) {
  if (!listener) return true;
  jclass cls = env->GetObjectClass(listener);
  if (!cls || env->ExceptionCheck()) return false;
  jmethodID mid = env->GetMethodID(cls, "onProgress", "(IILjava/lang/String;)V");
  if (!mid || env->ExceptionCheck()) return false;
  opt->on_progress = [env, listener, mid](int done, int total, const char* phase) {
    if (env->ExceptionCheck()) return;
    jstring jphase = sherpaonnx::NewJStringUtf8(env, phase ? phase : "");
    if (!jphase || env->ExceptionCheck()) return;
    env->CallVoidMethod(listener, mid, static_cast<jint>(done), static_cast<jint>(total), jphase);
    if (env->ExceptionCheck()) env->ExceptionClear();  // Progress callbacks are best effort.
    env->DeleteLocalRef(jphase);
  };
  return true;
}

}  // namespace

extern "C" {

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_document_DocumentNative_nativeExtractTextInto(
    JNIEnv* env, jclass, jstring jpath, jint fd, jstring jbufferId,
    jobject progress) {
  return sherpaonnx::JniResult(env, "Document text extraction", [&] {
    const auto path = sherpaonnx::JStringToUtf8(env, jpath);
    if (env->ExceptionCheck()) return Value{};
    sherpa_onnx::document::ExtractOptions opt;
    if (!BindProgress(env, progress, &opt)) return Value{};
    const auto result = sherpa_onnx::document::ExtractDocumentText(
        sherpa_onnx::fileio::MakeSeekableSource(path, fd), opt);
    if (env->ExceptionCheck()) return Value{};
    if (!result.ok) return Status(false, result.error_code, result.error_message);
    const auto id = sherpaonnx::JStringToUtf8(env, jbufferId);
    if (env->ExceptionCheck()) return Value{};
    std::string error;
    if (!sherpa_onnx::document::PopulateTextBufferFromDocument(id, result, &error)) {
      return Status(false, "DOCUMENT_INVALID_ARGUMENT",
                    error.empty() ? "Failed to populate text buffer" : error);
    }
    auto out = Status(true);
    out.Set("format", Value::String(result.format));
    out.Set("sectionCount", Value::Int(result.sections.size()));
    out.Set("spatialSpanCount", Value::Int(result.spans.size()));
    out.Set("sections", SectionList(result.sections));
    out.Set("imageOnlySections", SectionList(result.image_only_sections));
    if (result.structure) out.Set("structure", sherpaonnx::BuildStructureSummary(*result.structure));
    return out;
  });
}

/** HashMap: ok, format ("" when unrecognized), errorCode?, errorMessage?. */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_document_DocumentNative_nativeDetectFormat(JNIEnv* env, jclass, jstring jpath,
                                                              jint fd) {
  return sherpaonnx::JniResult(env, "Document format detection", [&] {
    const auto path = sherpaonnx::JStringToUtf8(env, jpath);
    if (env->ExceptionCheck()) return Value{};
    std::string code, message;
    const auto format = sherpa_onnx::document::DetectDocumentFormat(
        sherpa_onnx::fileio::MakeSeekableSource(path, fd), &code, &message);
    auto out = Status(code.empty(), code, message);
    out.Set("format", Value::String(format));
    return out;
  });
}

JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_document_DocumentNative_nativeExtractImages(
    JNIEnv* env, jclass, jstring jpath, jint fd, jint maxSide,
    jboolean allImages, jboolean lazy, jint hotFrames, jobject progress) {
  return sherpaonnx::JniResult(env, "Document image extraction", [&] {
    sherpa_onnx::document::ExtractOptions opt;
    opt.max_side = maxSide;
    opt.all_images = allImages == JNI_TRUE;
    opt.lazy = lazy == JNI_TRUE;
    if (!BindProgress(env, progress, &opt)) return Value{};
    const auto path = sherpaonnx::JStringToUtf8(env, jpath);
    if (env->ExceptionCheck()) return Value{};
    auto result = sherpa_onnx::document::ExtractDocumentImages(
        sherpa_onnx::fileio::MakeSeekableSource(path, fd), opt);
    if (env->ExceptionCheck()) return Value{};
    if (!result.ok) {
      auto out = Status(false, result.error_code, result.error_message);
      out.Set("format", Value::String(result.format));
      out.Set("frameCount", Value::Int(0));
      return out;
    }
    // The lazy buffer owns its duplicate of the archive fd until release.
    const auto created = sherpa_onnx::document::CreateImageBufferFromDocument(result, maxSide, hotFrames);
    auto out = created.ok ? Status(true, result.error_code, result.error_message)
                          : Status(false, created.errorCode.empty() ? "DOCUMENT_OPEN_FAILED" : created.errorCode,
                                   created.errorMessage);
    out.Set("format", Value::String(result.format));
    if (created.ok) {
      out.Set("bufferId", Value::String(created.bufferId));
      out.Set("frameCount", Value::Int(created.info.frameCount));
    }
    return out;
  });
}

}  // namespace
