#pragma once

#ifdef __ANDROID__

#include "compose/GpuExportPlatform.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * Registers the Android platform for `CreateGpuExportPlatform` (G5): a GLES 3.0
 * device per export, on the export's thread (it can take an encoder's input
 * Surface: `windowFormat` RGBA8888);
 *  - MediaCodec decoders into a SurfaceTexture where the colour probe of the
 *    decoder allows it (`ExternalPlanFor`: YUV_target, the driver's RGB as is
 *    or undone), else their CPU frames through the plane upload; FFmpeg through
 *    the upload;
 *  - MediaCodec encoders on API 26+ through their input Surface, with the
 *    encoder colour probe (cached per encoder and declared output) deciding
 *    what the stream says; readback into NV12 buffers on API 24-25, for the
 *    bundled libvpx encoder and for an encoder whose probe is untrusted.
 */
void RegisterAndroidGpuExportPlatform();

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

#endif  // __ANDROID__
