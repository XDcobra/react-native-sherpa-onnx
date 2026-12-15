package com.sherpaonnx.ocr.core

/**
 * The OCR codes the Kotlin bridge rejects with itself (detect, buffers, run failures). The init and
 * instance codes of the native side (invalid option, init failed, out of memory, provider failed,
 * instance busy, instance not found) come from the shared C++ code row (ocr/sherpa-onnx-ocr-init.h
 * `kOcrCodes`). Must match iOS and TypeScript.
 */
object OcrErrorCodes {
  const val INSTANCE_NOT_FOUND = "OCR_INSTANCE_NOT_FOUND"
  const val INVALID_ARGUMENT = "OCR_INVALID_ARGUMENT"
  const val DETECT_FAILED = "OCR_DETECT_FAILED"
  const val RECOGNIZE_FAILED = "OCR_RECOGNIZE_FAILED"
  const val CANCELLED = "OCR_CANCELLED"
  const val ALREADY_POPULATED = "OCR_ALREADY_POPULATED"
  const val INTERNAL_ERROR = "OCR_INTERNAL_ERROR"
  const val INIT_FAILED = "OCR_INIT_FAILED"
  /** The native release failed unexpectedly (a destroy never waits and is never busy). */
  const val DESTROY_FAILED = "OCR_DESTROY_FAILED"
}
