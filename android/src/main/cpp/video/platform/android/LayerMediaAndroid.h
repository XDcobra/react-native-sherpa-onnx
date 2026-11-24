#pragma once

#ifdef __ANDROID__

#include <jni.h>

#include <cstdint>

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Resolves `com.sherpaonnx.video.image.LayerMedia` (E24) from a Java-initiated
 * JNI call (the app class loader) and registers, when it is there:
 *  - the compositor's image decoder (`ImageDecoder` / `BitmapFactory` into a
 *    bitmap, its pixels locked and copied once into the texture's buffer);
 *  - the decoder budget's hardware numbers (`MediaCodecInfo`, cached per
 *    codec and size) and the device's RAM.
 * False when the class is missing.
 */
bool InitLayerMediaBridge(JNIEnv* env, int64_t totalRamBytes);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
