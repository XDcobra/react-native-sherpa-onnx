#pragma once

#include <cstdint>
#include <string>

#include "compose/ImageDecode.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * E24 images on Apple platforms: ImageIO decodes the file with its EXIF
 * orientation applied (`kCGImageSourceCreateThumbnailWithTransform`), scaled
 * to at most `maxSide` while decoding, and CoreGraphics draws it into
 * premultiplied RGBA8 sRGB. Any format ImageIO reads (JPEG, PNG, HEIC, WebP,
 * GIF's first frame, TIFF, BMP).
 */
Status DecodeImageWithImageIO(const std::string& path, int maxSide, DecodedImage* out);

/** Registers `DecodeImageWithImageIO` as the compositor's image decoder. */
void RegisterImageIODecoder();

/**
 * The decoder budget's numbers on Apple platforms (E24): VideoToolbox has no
 * instance or rate API, so the hardware rate is a table by RAM (4 / 6 / 8
 * streams of 1080p30 for up to 3 / 6 / more GB), the decoder present where
 * `VTIsHardwareDecodeSupported` says so (in the simulator, whose VideoToolbox
 * decodes in software on the host, always).
 */
void RegisterAppleDecoderBudget(uint64_t physicalMemoryBytes);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
