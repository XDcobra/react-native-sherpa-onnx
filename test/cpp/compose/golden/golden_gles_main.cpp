// GLES side of the compositor golden tests (an Android executable run from
// adb, scripts/compose/run_gles_goldens.sh): the device under test with its
// capability report, the hand-written external stage on an EGLImage, and the
// preview's EglWindowGl on an ES 3 context presenting into a window and
// handing it back (the FFmpeg preview path's surface hand-over).
//
// GOLDEN_NO_NORM16=1 runs the device as if GL_EXT_texture_norm16 were absent,
// so a device with it covers the integer-plane path too.

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <android/hardware_buffer.h>
#include <android/native_window.h>
#include <media/NdkImageReader.h>

#include <chrono>
#include <cstdlib>
#include <thread>

#include "golden_common.h"
#include "platform/android/EglWindowGl.h"
#include "platform/android/GlesGpuDevice.h"

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::compose;
using namespace sherpa_onnx::video::compose::golden;

namespace sherpa_onnx {
namespace video {
namespace compose {
namespace golden {

namespace {

bool HasEgl(const std::string& exts, const char* name) {
  return (" " + exts + " ").find(std::string(" ") + name + " ") != std::string::npos;
}

}  // namespace

std::unique_ptr<GpuDevice> CreateGoldenDevice(std::string* error) {
  GlesDeviceOptions o;
  o.disableNorm16 = std::getenv("GOLDEN_NO_NORM16") != nullptr;
  auto d = GlesGpuDevice::Create(o);
  if (!d.ok()) {
    *error = d.status.errorCode + ": " + d.status.errorMessage;
    return nullptr;
  }
  const GpuCaps& c = d.value->caps();
  const std::string& egl = d.value->eglExtensions();
  auto yn = [](bool b) { return b ? "yes" : "no"; };
  std::printf("GPU GLES: %s | %s\n", c.renderer.c_str(), c.version.c_str());
  std::printf(
      "CAPS GL_EXT_YUV_target=%s GL_EXT_texture_norm16=%s%s half_float_renderable=%s "
      "GL_EXT_color_buffer_half_float=%s GL_EXT_color_buffer_float=%s "
      "GL_OES_EGL_image_external_essl3=%s max_texture=%d\n",
      yn(c.yuvTarget), yn(d.value->HasGlExtension("GL_EXT_texture_norm16")),
      o.disableNorm16 ? " (disabled for this run)" : "", yn(HalfFloatRenderable(c)),
      yn(c.colorBufferHalfFloat), yn(c.colorBufferFloat), yn(c.externalEssl3),
      c.maxTextureSize);
  std::printf(
      "CAPS EGL_KHR_surfaceless_context=%s EGL_ANDROID_presentation_time=%s "
      "EGL_ANDROID_get_native_client_buffer=%s EGL_EXT_gl_colorspace_bt2020_pq=%s "
      "EGL_EXT_gl_colorspace_bt2020_hlg=%s\n",
      yn(HasEgl(egl, "EGL_KHR_surfaceless_context")),
      yn(HasEgl(egl, "EGL_ANDROID_presentation_time")),
      yn(HasEgl(egl, "EGL_ANDROID_get_native_client_buffer")),
      yn(HasEgl(egl, "EGL_EXT_gl_colorspace_bt2020_pq")),
      yn(HasEgl(egl, "EGL_EXT_gl_colorspace_bt2020_hlg")));
  std::fflush(stdout);
  return std::move(d.value);
}

}  // namespace golden
}  // namespace compose
}  // namespace video
}  // namespace sherpa_onnx

namespace {

/** A known RGBA pattern, distinct per row and column. */
std::vector<uint8_t> Pattern(int w, int h) {
  std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
  for (int y = 0; y < h; ++y) {
    for (int x = 0; x < w; ++x) {
      uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
      p[0] = static_cast<uint8_t>(x * 255 / std::max(w - 1, 1));
      p[1] = static_cast<uint8_t>(y * 255 / std::max(h - 1, 1));
      p[2] = static_cast<uint8_t>(((x / 4 + y / 4) % 2) ? 220 : 30);
      p[3] = 255;
    }
  }
  return px;
}

}  // namespace

TEST(ComposeGoldenGles, ExternalStageOnAnEglImage) {
  GOLDEN_DEVICE_OR_SKIP();
  auto& gles = static_cast<GlesGpuDevice&>(dev);
  if (!gles.caps().externalEssl3 ||
      (" " + gles.eglExtensions() + " ").find(" EGL_ANDROID_get_native_client_buffer ") ==
          std::string::npos) {
    GTEST_SKIP() << "no external ESSL3 sampling or native client buffers";
  }
  constexpr int kW = 32;
  constexpr int kH = 16;
  AHardwareBuffer_Desc hd = {};
  hd.width = kW;
  hd.height = kH;
  hd.layers = 1;
  hd.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
  hd.usage = AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
  AHardwareBuffer* hb = nullptr;
  ASSERT_EQ(AHardwareBuffer_allocate(&hd, &hb), 0);
  AHardwareBuffer_describe(hb, &hd);
  const std::vector<uint8_t> px = Pattern(kW, kH);
  void* mem = nullptr;
  ASSERT_EQ(AHardwareBuffer_lock(hb, AHARDWAREBUFFER_USAGE_CPU_WRITE_OFTEN, -1, nullptr, &mem), 0);
  for (int y = 0; y < kH; ++y) {
    std::memcpy(static_cast<uint8_t*>(mem) + static_cast<size_t>(y) * hd.stride * 4,
                &px[static_cast<size_t>(y) * kW * 4], kW * 4);
  }
  AHardwareBuffer_unlock(hb, nullptr);
  auto getClientBuffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
      eglGetProcAddress("eglGetNativeClientBufferANDROID"));
  auto createImage =
      reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
  auto destroyImage =
      reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
  ASSERT_TRUE(getClientBuffer && createImage && destroyImage);
  const EGLint imageAttrs[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
  EGLImageKHR image = createImage(gles.eglDisplay(), EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                  getClientBuffer(hb), imageAttrs);
  ASSERT_NE(image, EGL_NO_IMAGE_KHR);
  ExternalImageDesc ed;
  ed.platformImage = image;
  ed.width = kW;
  ed.height = kH;
  auto ext = dev.ImportExternal(ed);
  ASSERT_TRUE(ext.ok()) << ext.status.errorMessage;

  FrameBinding f;
  f.external = true;
  f.planes[0] = ext.value;
  f.planeCount = 1;
  // What SurfaceTexture.getTransformMatrix gave on the emulator (G0): a y flip.
  const float flip[16] = {1, 0, 0, 0, 0, -1, 0, 0, 0, 0, 1, 0, 0, 1, 0, 1};
  std::memcpy(f.externalTransform, flip, sizeof(flip));
  Scene s;
  s.canvas.width = kW;
  s.canvas.height = kH;
  Draw d;
  d.source.kind = DrawKind::Video;
  d.source.width = kW;
  d.source.height = kH;
  d.srcRect = {0, 0, kW, kH};
  d.dst = {kW / 2.0, kH / 2.0, kW, kH, 0, false};
  s.draws.push_back(d);
  auto canvas = renderer.CreateTarget(kW, kH, TextureFormat::Rgba8);
  ASSERT_TRUE(canvas.ok());
  const Status st = renderer.Render(s, [&](const Draw&) { return &f; }, canvas.value);
  ASSERT_TRUE(st.ok) << st.errorMessage;
  Readout gpu;
  ASSERT_TRUE(ReadTarget(dev, canvas.value, &gpu).ok);
  renderer.ReleaseTarget(&canvas.value);
  dev.ReleaseTexture(ext.value);
  destroyImage(gles.eglDisplay(), image);
  AHardwareBuffer_release(hb);
  std::vector<double> want(px.size());
  for (size_t i = 0; i < px.size(); ++i) {
    want[i] = px[i] / 255.0;
  }
  // RGBA through the driver's path: no YUV matrix, so the stage passes it on.
  Expect("external oes eglimage rgba (y-flip transform)", Compare(gpu, want, 255, true),
         kMaxCodes8, kMinPsnr8);
}

TEST(ComposeGoldenGles, EglWindowGlPresentsOnEs3AndHandsTheWindowBack) {
  constexpr int kW = 64;
  constexpr int kH = 32;
  AImageReader* reader = nullptr;
  ASSERT_EQ(AImageReader_newWithUsage(kW, kH, AIMAGE_FORMAT_RGBA_8888,
                                      AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN |
                                          AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT,
                                      3, &reader),
            AMEDIA_OK);
  ANativeWindow* window = nullptr;
  ASSERT_EQ(AImageReader_getWindow(reader, &window), AMEDIA_OK);
  const std::vector<uint8_t> px = Pattern(kW, kH);
  {
    preview::EglWindowGl gl;
    const Status open = gl.Open(window);
    ASSERT_TRUE(open.ok) << open.errorMessage;
    std::printf("EGLWINDOW client version %d\n", gl.clientVersion());
    EXPECT_EQ(gl.clientVersion(), 3) << "the preview runs on an ES 3 context";
    const Status draw = gl.Draw(px.data(), kW, kH, false);
    ASSERT_TRUE(draw.ok) << draw.errorMessage;
    AImage* img = nullptr;
    for (int i = 0; i < 100 && AImageReader_acquireNextImage(reader, &img) != AMEDIA_OK; ++i) {
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_NE(img, nullptr) << "no frame reached the window";
    uint8_t* data = nullptr;
    int len = 0;
    int32_t stride = 0;
    ASSERT_EQ(AImage_getPlaneData(img, 0, &data, &len), AMEDIA_OK);
    ASSERT_EQ(AImage_getPlaneRowStride(img, 0, &stride), AMEDIA_OK);
    int worst = 0;
    for (int y = 0; y < kH; ++y) {
      for (int x = 0; x < kW; ++x) {
        for (int c = 0; c < 3; ++c) {
          const int got = data[y * stride + x * 4 + c];
          const int want = px[(static_cast<size_t>(y) * kW + x) * 4 + c];
          worst = std::max(worst, std::abs(got - want));
        }
      }
    }
    AImage_delete(img);
    std::printf("GOLDEN %-44s max %d codes\n", "eglwindowgl present (row 0 on top)", worst);
    EXPECT_LE(worst, 1);
    gl.Close();
  }
  // The EGL surface is gone, so another producer can connect: the hand-over
  // a MediaCodec decoder relies on after the FFmpeg preview.
  ANativeWindow_Buffer buf;
  const int32_t lock = ANativeWindow_lock(window, &buf, nullptr);
  EXPECT_EQ(lock, 0) << "the window is still connected to EGL";
  if (lock == 0) {
    ANativeWindow_unlockAndPost(window);
  }
  AImageReader_delete(reader);
}
