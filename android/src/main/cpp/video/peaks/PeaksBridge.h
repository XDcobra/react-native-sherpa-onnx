#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace sherpa_onnx {
namespace video {
namespace peaks {

/**
 * The platform bridges' side of the peaks (JNI and Objective-C++ share it).
 * Every call returns a small JSON object; a failure is
 * `{"errorCode": …, "message": …}`.
 */
namespace bridge {

/**
 * `kind`: 0 AudioBuffer id, 1 file path, 2 offline video buffer id.
 * `numbers`: `[channels, bucketUs, buckets, fromUs, toUs, maxBuckets]`.
 * Answers `{"peaksId","bucketCount","bucketUs","channels","sampleRate",
 * "durationUs","startUs","byteLength","computeMs","workingBytes",
 * "decodedFrames","storeBytes"}`. Blocks until done: run it off the UI thread.
 */
std::string Compute(int kind, const std::string& ref, const std::vector<double>& numbers,
                    const std::string& operationId);
/**
 * Draws a result as images (`PeaksRaster.h`) into one offline image buffer.
 * `numbers`: `[fromBucket, bucketsPerImage, images, width, height, gain]`;
 * `waveColor` / `backgroundColor` are the caller's colour strings
 * (`compose::ParseColorString`, no alpha: the image is opaque RGB). Answers
 * `{"imageBufferId","width","height","images","bucketCount"}`.
 */
std::string RenderImage(const std::string& peaksId, const std::vector<double>& numbers,
                        const std::string& waveColor, const std::string& backgroundColor);
/** Stops a running `Compute` with that operation id (if any). */
void Cancel(const std::string& operationId);
/** `{"released": bool}`. */
std::string Release(const std::string& peaksId);
/** `{"count","bytes"}` of the results held. */
std::string Stats();

std::string ErrorJson(const std::string& code, const std::string& message);

}  // namespace bridge
}  // namespace peaks
}  // namespace video
}  // namespace sherpa_onnx
