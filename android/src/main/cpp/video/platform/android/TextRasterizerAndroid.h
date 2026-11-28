#pragma once

#ifdef __ANDROID__

#include <jni.h>

#include <memory>

#include "compose/text/TextRaster.h"

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace text {

/**
 * Resolves `com.sherpaonnx.video.text.TextRaster` (E26). Call once from a
 * Java-initiated JNI call (the app class loader); false when the class is
 * missing.
 */
bool InitTextRasterBridge(JNIEnv* env);

/**
 * The Android text engine: `StaticLayout` (bidi, shaping, font fallback,
 * colour emoji) and `Canvas`, called through JNI from the compositor's
 * threads (a native thread attaches once). Null before `InitTextRasterBridge`
 * succeeded.
 */
std::unique_ptr<TextRasterizer> CreateAndroidTextRasterizer();

}  // namespace text
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
