#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "peaks/PeaksAccumulator.h"

namespace sherpa_onnx {
namespace video {
namespace peaks {

struct RasterOptions {
  /** First bucket of the first image. */
  int64_t fromBucket = 0;
  /** Buckets one image covers; image `i` starts at `fromBucket + i * bucketsPerImage`. */
  int64_t bucketsPerImage = 0;
  int images = 1;
  /** Pixels per image. */
  int width = 0;
  int height = 0;
  /** 0..1: scales the amplitude (1 draws a full-scale sample to the image's edge). */
  float gain = 1.0f;
  uint8_t wave[3] = {0x25, 0x63, 0xEB};
  uint8_t background[3] = {0x11, 0x18, 0x27};
};

/**
 * Draws peaks as pixels: one RGB image per `bucketsPerImage` buckets, a
 * vertical line per pixel column from the column's highest sample to its
 * lowest (at least one pixel, so silence is a flat line). Every pixel column
 * takes the buckets `[floor(x·n/width), floor((x+1)·n/width))` of its image,
 * merged. Stereo peaks draw left above right, each in its own lane. An image
 * that starts past the last bucket is background only; one that is cut short
 * by the end keeps the rest as background.
 *
 * The images go into one offline image buffer (frame `i` = image `i`), shown
 * by `OfflineImageBufferFrameView` like thumbnails: drawing a timeline then
 * costs one `ImageView` per tile and no per-frame work.
 */
Status RasterizePeaks(const PeaksData& data, const RasterOptions& options,
                      std::string* imageBufferId);

/** The pixels of one image (host tests read them without the image registry). */
std::vector<uint8_t> RasterizeImage(const PeaksData& data, const RasterOptions& options,
                                    int image);

}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
