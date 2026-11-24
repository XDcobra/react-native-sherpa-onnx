#pragma once

#include "ImageDecoder.h"
#include "codec/CodecCatalog.h"
#include "codec/CodecTypes.h"

namespace sherpa_onnx {
namespace image {

/**
 * Provider-shaped wrapper around the portable ImageDecoder (stb / libwebp).
 * Platform backends (AImageDecoder, ImageIO) implement the same surface in
 * later phases; this type is the portable / software origin.
 */
class ImageDecodeBackend {
 public:
  virtual ~ImageDecodeBackend() = default;
  virtual bool Supports(DecodeFormat format) const = 0;
  virtual DecodeResult Decode(const uint8_t* data, size_t size,
                              const DecodeOptions& opts) = 0;
  virtual const char* ProviderName() const = 0;
};

class StbImageDecodeBackend : public ImageDecodeBackend {
 public:
  bool Supports(DecodeFormat format) const override {
    return format != DecodeFormat::Heic && format != DecodeFormat::Unknown;
  }
  DecodeResult Decode(const uint8_t* data, size_t size,
                      const DecodeOptions& opts) override {
    return ImageDecoder::DecodeBytes(data, size, opts);
  }
  const char* ProviderName() const override { return "stb"; }
};

/** How long a decode waits for a free image-decoder slot, in milliseconds. */
inline constexpr int kImageDecodePoolWaitMs = 2000;

/**
 * Decodes through the codec catalog. The decoder slots are shared by every
 * image buffer (a neighbour prefetch holds one while it decodes), so a busy
 * pool is waited for up to `poolWaitMs` before the call fails with the
 * decoder error.
 */
DecodeResult DecodeWithPolicy(const uint8_t* data, size_t size,
                              const DecodeOptions& opts,
                              const std::string& ownerKey,
                              int poolWaitMs = kImageDecodePoolWaitMs);

void RegisterPlatformImageProviders();

inline void RegisterPortableImageProviders() {
  using sherpa_onnx::codec::CodecCatalog;
  using sherpa_onnx::codec::Direction;
  using sherpa_onnx::codec::Media;
  using sherpa_onnx::codec::Origin;
  using sherpa_onnx::codec::Provider;
  using sherpa_onnx::codec::Tier;
  for (const char* codec : {"jpeg", "png", "webp", "gif", "bmp"}) {
    Provider p;
    p.media = Media::Image;
    p.dir = Direction::Decode;
    p.codec = codec;
    p.tier = Tier::Software;
    p.origin = Origin::Bundled;
    p.name = "stb";
    CodecCatalog::Instance().Register(p);
  }
}

}  // namespace image
}  // namespace sherpa_onnx
