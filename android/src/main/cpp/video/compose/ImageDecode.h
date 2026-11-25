#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "VideoTypes.h"

namespace sherpa_onnx {
namespace video {
namespace compose {

/**
 * An image of an E24 layer or an E16 still segment, decoded for a texture:
 * RGBA8, premultiplied, sRGB, row 0 the top row, EXIF orientation applied
 * (the size is the upright size), at most `maxSide` on its longer side.
 */
struct DecodedImage {
  int width = 0;
  int height = 0;
  std::vector<uint8_t> rgba;
  /** The platform decoder ("ImageDecoder", "BitmapFactory", "ImageIO"). */
  std::string decoder;
};

/**
 * The platform's image decoder: Android `ImageDecoder` (API 28+) or
 * `BitmapFactory` + `ExifInterface` below it, through JNI; Apple ImageIO.
 * Registered once by the platform's init; the decode never goes through JS.
 */
using ImageDecodeFn =
    std::function<Status(const std::string& path, int maxSide, DecodedImage* out)>;

void RegisterImageDecoder(ImageDecodeFn fn);

/**
 * Decodes `path` with the registered decoder. `maxSide` <= 0: the image's own
 * size. Fails with `VIDEO_BUFFER_INVALID_STATE` when no decoder is registered (a host
 * test without one), and with `VIDEO_INVALID_ARGUMENT` naming the file when it
 * cannot be read or decoded.
 */
Status DecodeImageFile(const std::string& path, int maxSide, DecodedImage* out);

/** Longest side to decode an image to for a canvas of w x h (the canvas' longer side, at most 4096). */
int ImageDecodeSide(int canvasWidth, int canvasHeight);

}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx
