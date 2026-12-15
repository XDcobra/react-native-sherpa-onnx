#include <jni.h>
#include "jni/jni_utf8.h"

#include <cstdint>
#include <string>
#include <vector>

#include "ImageMmapThreshold.h"
#include "ImageRegistry.h"
#include "pdf/PdfFeatureGuard.h"
#include "pdf/PdfLazySession.h"
#include "pdf/PdfPageRasterizer.h"
#include "document/DocStructureJsValue.h"
#include "common/Utf8.h"
#include "pdf/PdfTextLayerExtractor.h"
#include "pdf/PdfTextPopulate.h"
#include "pdf/PdfTypes.h"
#include "jni/jni_result.h"

namespace {

using so::Value;

bool ReadPages(JNIEnv* env, jintArray input, std::vector<int>* pages) {
  if (!input) return true;
  const jsize count = env->GetArrayLength(input);
  if (env->ExceptionCheck()) return false;
  pages->resize(static_cast<size_t>(count));
  if (count) env->GetIntArrayRegion(input, 0, count, pages->data());
  return !env->ExceptionCheck();
}

Value Failure(const std::string& code, const std::string& message) {
  auto out = Value::MakeMap();
  out.Set("ok", Value::Bool(false));
  if (!code.empty()) out.Set("errorCode", Value::String(code));
  if (!message.empty()) out.Set("errorMessage", Value::String(message));
  return out;
}

Value RasterResult(const sherpa_onnx::image::ImageRegistry::CreateResult& created, int pages) {
  if (!created.ok) {
    return Failure(created.errorCode.empty() ? sherpa_onnx::pdf::kErrInternal : created.errorCode,
                   created.errorMessage);
  }
  const auto& info = created.info;
  auto out = Value::MakeMap();
  out.Set("ok", Value::Bool(true));
  out.Set("bufferId", Value::String(info.bufferId));
  out.Set("kind", Value::String("offlineImageBuffer"));
  out.Set("state", Value::String(sherpa_onnx::image::BufferStateName(info.state)));
  out.Set("frameCount", Value::Int(info.frameCount));
  out.Set("totalBytes", Value::Int(info.totalBytes));
  out.Set("storageKind", Value::String(sherpa_onnx::image::StorageKindName(info.storageKind)));
  out.Set("pageCount", Value::Int(pages));
  return out;
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_sherpaonnx_pdf_PdfNative_nativeIsPdfiumEnabled(JNIEnv*, jclass) {
  return sherpa_onnx::pdf::IsPdfiumCompiledIn() ? JNI_TRUE : JNI_FALSE;
}

/**
 * Extract the PDF text layer straight into an empty offline text buffer (text,
 * line spans and, for layout "paragraphs", the reading structure; same path as
 * iOS). Returns HashMap: ok, errorCode?, errorMessage?, pageCount,
 * pagesWithText, utf16Length, spatialSpanCount, structure?.
 */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_pdf_PdfNative_nativeExtractTextLayer(
    JNIEnv* env,
    jclass,
    jstring jpath,
    jint fd,
    jintArray pagesOrNull,
    jstring passwordOrNull,
    jstring layoutOrNull,
    jstring textOutBufferId) {
  return sherpaonnx::JniResult(env, "PDF text extraction", [&] {
    sherpa_onnx::pdf::ExtractOptions opts;
    if (!ReadPages(env, pagesOrNull, &opts.pages)) return Value{};
    opts.password = sherpaonnx::JStringToUtf8(env, passwordOrNull);
    if (env->ExceptionCheck()) return Value{};
    const auto layout = sherpaonnx::JStringToUtf8(env, layoutOrNull);
    if (env->ExceptionCheck()) return Value{};
    if (layout == "paragraphs") opts.layout = sherpa_onnx::pdf::PdfTextLayout::kParagraphs;
    const auto path = sherpaonnx::JStringToUtf8(env, jpath);
    if (env->ExceptionCheck()) return Value{};
    const auto result = sherpa_onnx::pdf::ExtractPdfTextLayer(
        sherpa_onnx::fileio::MakeSeekableSource(path, fd), opts);
    if (!result.ok) return Failure(result.error_code, result.error_message);
    const auto id = sherpaonnx::JStringToUtf8(env, textOutBufferId);
    if (env->ExceptionCheck()) return Value{};
    std::string error;
    if (!sherpa_onnx::pdf::PopulateTextFromPdf(id, result, &error)) {
      return Failure(sherpa_onnx::pdf::kErrInvalidArgument,
                     error.empty() ? "Failed to populate text buffer" : error);
    }
    auto out = Value::MakeMap();
    out.Set("ok", Value::Bool(true));
    out.Set("pageCount", Value::Int(result.page_count));
    out.Set("pagesWithText", Value::Int(result.pages_with_text));
    out.Set("utf16Length", Value::Int(sherpaonnx::Utf16Length(result.text)));
    out.Set("spatialSpanCount", Value::Int(result.spans.size()));
    if (result.structure) out.Set("structure", sherpaonnx::BuildStructureSummary(*result.structure));
    return out;
  });
}

/**
 * Rasterize PDF pages into a new OfflineImageBuffer.
 * strategy: "rasterize-all" (default) or "lazy-lru".
 * hotFrames: only for lazy-lru (clamped in registry).
 * Returns HashMap:
 *   ok (Boolean), errorCode?, errorMessage?,
 *   bufferId, kind, state, frameCount, totalBytes, storageKind, pageCount
 */
JNIEXPORT jobject JNICALL
Java_com_sherpaonnx_pdf_PdfNative_nativeRasterizePages(
    JNIEnv* env,
    jclass,
    jstring jpath,
    jint fd,
    jintArray pagesOrNull,
    jint dpi,
    jint maxSide,
    jstring strategyOrNull,
    jint hotFrames,
    jstring passwordOrNull) {
  return sherpaonnx::JniResult(env, "PDF rasterization", [&] {
    const auto path = sherpaonnx::JStringToUtf8(env, jpath);
    if (env->ExceptionCheck()) return Value{};
    const auto src = sherpa_onnx::fileio::MakeSeekableSource(path, fd);
    sherpa_onnx::pdf::RasterOptions opts;
    if (!ReadPages(env, pagesOrNull, &opts.pages)) return Value{};
    opts.dpi = dpi > 0 ? dpi : 144;
    opts.max_side = maxSide;
    opts.password = sherpaonnx::JStringToUtf8(env, passwordOrNull);
    if (env->ExceptionCheck()) return Value{};
    const auto strategy = sherpaonnx::JStringToUtf8(env, strategyOrNull);
    if (env->ExceptionCheck()) return Value{};
    auto& registry = sherpa_onnx::image::ImageRegistry::Instance();
    if (strategy == "lazy-lru") {
      std::string code, message;
      auto session = sherpa_onnx::pdf::PdfLazySession::Open(
          src, opts.dpi, maxSide, &code, &message, sherpa_onnx::pdf::PdfPasswordOrNull(opts.password));
      if (!session) return Failure(code.empty() ? sherpa_onnx::pdf::kErrInternal : code, message);
      const int count = session->page_count();
      return RasterResult(registry.CreateLazyPdfSlots(std::move(session), opts.pages, hotFrames), count);
    }
    auto raster = sherpa_onnx::pdf::RasterizePdfPages(src, opts);
    if (!raster.ok) return Failure(raster.error_code, raster.error_message);
    return RasterResult(registry.CreateFromRgbFrames(
        std::move(raster.frames), sherpa_onnx::image::ImageThresholdPathType::FileOrigin),
        raster.page_count);
  });
}

}  // extern "C"
