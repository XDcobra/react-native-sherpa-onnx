// E24 layer images on Apple platforms: ImageIO decodes with the EXIF
// orientation applied (all eight), premultiplied RGBA8, scaled to maxSide.
// Fixtures: scripts/compose/make_exif_fixtures.py (stored picture red | green
// over blue | white, 32 x 24, orientation 1..8 in EXIF).

#include <gtest/gtest.h>

#include <array>
#include <cstdlib>
#include <string>

#include "ImageIOImageDecoder.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;

namespace {

std::string Fixture(const std::string& name) { return "test/fixtures/layers/" + name; }

enum Colour { R, G, B, W };

std::array<int, 3> Rgb(Colour c) {
  switch (c) {
    case R:
      return {255, 0, 0};
    case G:
      return {0, 255, 0};
    case B:
      return {0, 0, 255};
    case W:
      return {255, 255, 255};
  }
  return {0, 0, 0};
}

/** Displayed corners (top-left, top-right, bottom-left, bottom-right) per orientation. */
struct Expected {
  int orientation;
  int width;
  int height;
  Colour tl, tr, bl, br;
};

const Expected kAll[] = {
    {1, 32, 24, R, G, B, W}, {2, 32, 24, G, R, W, B}, {3, 32, 24, W, B, G, R},
    {4, 32, 24, B, W, R, G}, {5, 24, 32, R, B, G, W}, {6, 24, 32, B, R, W, G},
    {7, 24, 32, W, G, B, R}, {8, 24, 32, G, W, R, B},
};

void ExpectNear(const DecodedImage& img, int x, int y, Colour c, const std::string& what) {
  const uint8_t* p = img.rgba.data() + (static_cast<size_t>(y) * img.width + x) * 4;
  const auto want = Rgb(c);
  for (int k = 0; k < 3; ++k) {
    EXPECT_NEAR(p[k], want[k], 40) << what << " channel " << k;
  }
  EXPECT_EQ(p[3], 255) << what;
}

}  // namespace

TEST(LayerImageApple, EveryExifOrientationIsApplied) {
  for (const Expected& e : kAll) {
    DecodedImage img;
    const std::string f = Fixture("exif_orient" + std::to_string(e.orientation) + "_32x24.jpg");
    const Status st = DecodeImageWithImageIO(f, 0, &img);
    ASSERT_TRUE(st.ok) << f << ": " << st.errorMessage;
    EXPECT_EQ(img.decoder, "ImageIO");
    ASSERT_EQ(img.width, e.width) << "orientation " << e.orientation;
    ASSERT_EQ(img.height, e.height) << "orientation " << e.orientation;
    const std::string at = "orientation " + std::to_string(e.orientation);
    // Two pixels in from each corner: away from the JPEG's colour bleed at the quadrant edges.
    ExpectNear(img, 2, 2, e.tl, at + " top-left");
    ExpectNear(img, img.width - 3, 2, e.tr, at + " top-right");
    ExpectNear(img, 2, img.height - 3, e.bl, at + " bottom-left");
    ExpectNear(img, img.width - 3, img.height - 3, e.br, at + " bottom-right");
  }
}

TEST(LayerImageApple, PngAlphaIsPremultiplied) {
  DecodedImage img;
  ASSERT_TRUE(DecodeImageWithImageIO(Fixture("layer_alpha_40x20.png"), 0, &img).ok);
  ASSERT_EQ(img.width, 40);
  ASSERT_EQ(img.height, 20);
  const uint8_t* half = img.rgba.data() + (10 * 40 + 5) * 4;
  EXPECT_NEAR(half[3], 128, 2);
  EXPECT_NEAR(half[0], 128, 3) << "red times its alpha";
  EXPECT_LE(half[1], 2);
  const uint8_t* opaque = img.rgba.data() + (10 * 40 + 30) * 4;
  EXPECT_EQ(opaque[3], 255);
  EXPECT_GE(opaque[2], 250);
}

TEST(LayerImageApple, ScaledToMaxSideWhileDecoding) {
  DecodedImage img;
  ASSERT_TRUE(DecodeImageWithImageIO(Fixture("exif_orient6_32x24.jpg"), 16, &img).ok);
  EXPECT_EQ(img.width, 12);
  EXPECT_EQ(img.height, 16);
  ASSERT_TRUE(DecodeImageWithImageIO(Fixture("exif_orient1_32x24.jpg"), 100, &img).ok);
  EXPECT_EQ(img.width, 32) << "never up";
}

TEST(LayerImageApple, RegisteredAsTheCompositorsDecoder) {
  RegisterImageIODecoder();
  DecodedImage img;
  ASSERT_TRUE(DecodeImageFile(Fixture("exif_orient8_32x24.jpg"), 0, &img).ok);
  EXPECT_EQ(img.width, 24);
  const Status missing = DecodeImageFile(Fixture("missing.png"), 0, &img);
  EXPECT_FALSE(missing.ok);
  EXPECT_EQ(missing.errorCode, kErrInvalidArgument);
  EXPECT_NE(missing.errorMessage.find("missing.png"), std::string::npos);
  RegisterImageDecoder(nullptr);
}
