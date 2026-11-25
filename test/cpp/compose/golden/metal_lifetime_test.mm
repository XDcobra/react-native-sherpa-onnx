// X-5: object lifetimes of the Metal device that the golden tests (which
// compare pixels) do not see.
//  - a device destroyed while a pass is open must end it before committing
//    (Metal aborts on an uncommitted encoder), and release the pixel buffer
//    textures the open buffer retained (`keep_`; seen with `leaks`, see the
//    X-5 notes);
//  - the per-frame work of the export block and the render thread runs on
//    threads without an autorelease pool: the device drains its own, so the
//    process footprint stays flat over many frames.

#import <CoreVideo/CoreVideo.h>
#import <Foundation/Foundation.h>

#include <mach/mach.h>

#include <unistd.h>

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include <gtest/gtest.h>

#include "MetalGpuDevice.h"

using namespace sherpa_onnx::video::compose;

namespace {

CVPixelBufferRef MakeBgra(int w, int h) {
  NSDictionary* attrs = @{
    (__bridge NSString*)kCVPixelBufferIOSurfacePropertiesKey : @{},
    (__bridge NSString*)kCVPixelBufferMetalCompatibilityKey : @YES,
  };
  CVPixelBufferRef pb = nullptr;
  CVPixelBufferCreate(kCFAllocatorDefault, w, h, kCVPixelFormatType_32BGRA,
                      (__bridge CFDictionaryRef)attrs, &pb);
  return pb;
}

int64_t Footprint() {
  task_vm_info_data_t info;
  mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &n) !=
      KERN_SUCCESS) {
    return -1;
  }
  return static_cast<int64_t>(info.phys_footprint);
}

extern "C" {
void* objc_autoreleasePoolPush(void);
void objc_autoreleasePoolPop(void*);
void _objc_autoreleasePoolPrint(void);
}

/** Objects the calling thread's autorelease pools hold ("N releases pending"). */
long PendingReleases() {
  fflush(stderr);
  const int saved = dup(2);
  std::string tmpl = std::string(NSTemporaryDirectory().UTF8String) + "metal_lifetime_poolXXXXXX";
  char* path = &tmpl[0];
  const int fd = mkstemp(path);
  if (fd < 0) return -1;
  dup2(fd, 2);
  _objc_autoreleasePoolPrint();
  fflush(stderr);
  dup2(saved, 2);
  close(saved);
  std::string text;
  char buf[4096];
  lseek(fd, 0, SEEK_SET);
  ssize_t n;
  while ((n = read(fd, buf, sizeof(buf))) > 0) text.append(buf, static_cast<size_t>(n));
  close(fd);
  unlink(path);
  const size_t at = text.find(" releases pending");
  if (at == std::string::npos) return -1;
  size_t b = at;
  while (b > 0 && isdigit(static_cast<unsigned char>(text[b - 1]))) --b;
  return b == at ? -1 : std::strtol(text.c_str() + b, nullptr, 10);
}

/** One frame like the export's: a pixel buffer as a target, a pass, a submission. */
bool Frame(GpuDevice* dev, CVPixelBufferRef pb) {
  ExternalImageDesc d;
  d.platformImage = pb;
  d.format = TextureFormat::Rgba8;
  auto t = dev->ImportExternal(d);
  if (!t.ok()) return false;
  auto rt = dev->CreateRenderTarget(t.value);
  if (!rt.ok()) return false;
  const ClearColor c{0.2f, 0.4f, 0.6f, 1.0f};
  bool ok = dev->BeginPass(rt.value, &c).ok && dev->EndPass().ok;
  auto f = dev->Submit();
  ok = ok && f.ok() && dev->Wait(f.value, 10'000'000).ok;
  dev->ReleaseRenderTarget(rt.value);
  dev->ReleaseTexture(t.value);
  return ok;
}

}  // namespace

TEST(MetalLifetime, DestroyingTheDeviceInsideAPassIsSafe) {
  auto d = CreateMetalGpuDevice();
  if (!d.ok()) GTEST_SKIP() << "no Metal device: " << d.status.errorMessage;
  CVPixelBufferRef pb = MakeBgra(16, 16);
  ASSERT_NE(pb, nullptr);
  ExternalImageDesc ed;
  ed.platformImage = pb;
  ed.format = TextureFormat::Rgba8;
  auto t = d.value->ImportExternal(ed);
  ASSERT_TRUE(t.ok());
  auto rt = d.value->CreateRenderTarget(t.value);
  ASSERT_TRUE(rt.ok());
  const ClearColor c{0, 0, 0, 1};
  ASSERT_TRUE(d.value->BeginPass(rt.value, &c).ok);
  d.value.reset();  // an open encoder: committing it unended would abort
  CVPixelBufferRelease(pb);
}

TEST(MetalLifetime, FramesOnAPoollessThreadLeaveNothingPending) {
  auto d = CreateMetalGpuDevice();
  if (!d.ok()) GTEST_SKIP() << "no Metal device: " << d.status.errorMessage;
  CVPixelBufferRef pb = MakeBgra(256, 256);
  ASSERT_NE(pb, nullptr);
  constexpr int kFrames = 2000;
  int64_t start = 0;
  int64_t end = 0;
  long pending = -1;
  bool ok = true;
  // The export block and the render thread have no autorelease pool of their
  // own: whatever a frame autoreleases stays pending until the thread ends. The
  // worker holds one pool around the loop to count what the frames left in it.
  std::thread worker([&] {
    void* outer = objc_autoreleasePoolPush();
    ok = Frame(d.value.get(), pb);
    start = Footprint();
    for (int i = 0; i < kFrames; ++i) ok = ok && Frame(d.value.get(), pb);
    end = Footprint();
    pending = PendingReleases();
    objc_autoreleasePoolPop(outer);
  });
  worker.join();
  ASSERT_TRUE(ok);
  std::printf("%d frames: %ld autoreleased objects pending, footprint %lld -> %lld bytes\n",
              kFrames, pending, static_cast<long long>(start), static_cast<long long>(end));
  ASSERT_GE(pending, 0) << "could not read the pool";
  EXPECT_LT(pending, 50) << "the frames leave their autoreleased objects behind";
  CVPixelBufferRelease(pb);
}
