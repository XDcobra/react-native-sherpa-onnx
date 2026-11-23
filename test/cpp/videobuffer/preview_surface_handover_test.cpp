#include "preview/SurfaceHandOver.h"

#include <gtest/gtest.h>

#include <memory>
#include <string>
#include <vector>

using namespace sherpa_onnx::video;
using namespace sherpa_onnx::video::preview;

namespace {

struct Log {
  std::vector<std::string> ev;
};

class FakeGl : public IWindowGl {
 public:
  FakeGl(Log* log, bool openOk = true) : log_(log), openOk_(openOk) {}
  Status Open(void* window) override {
    log_->ev.push_back("open");
    if (!openOk_) return Status::Fail("E", "open failed");
    open_ = true;
    window_ = window;
    return Status::Ok();
  }
  Status Draw(const uint8_t*, int w, int h, bool mirror) override {
    log_->ev.push_back(std::string("draw ") + std::to_string(w) + "x" +
                       std::to_string(h) + (mirror ? " mirror" : ""));
    return Status::Ok();
  }
  void Close() override {
    if (!open_) return;
    open_ = false;
    log_->ev.push_back("close");
  }
  bool isOpen() const override { return open_; }

 private:
  Log* log_;
  bool openOk_;
  bool open_ = false;
  void* window_ = nullptr;
};

class FakeRenderer : public IClosable {
 public:
  FakeRenderer(Log* log, std::string name) : log_(log), name_(std::move(name)) {
    log_->ev.push_back("make " + name_);
  }
  void Close() override { log_->ev.push_back("close " + name_); }

 private:
  Log* log_;
  std::string name_;
};

}  // namespace

TEST(WindowPresenter, OpensLazilyAndKeepsTheConnectionAcrossFrames) {
  Log log;
  WindowPresenter p(std::make_unique<FakeGl>(&log));
  int window = 0;
  EXPECT_FALSE(p.connected());
  uint8_t px[4] = {};
  ASSERT_TRUE(p.Present(&window, px, 2, 2, false).ok);
  ASSERT_TRUE(p.Present(&window, px, 2, 2, true).ok);
  EXPECT_TRUE(p.connected());
  EXPECT_EQ(log.ev, (std::vector<std::string>{"open", "draw 2x2",
                                              "draw 2x2 mirror"}));
}

TEST(WindowPresenter, ReleaseDisconnectsAndIsIdempotent) {
  Log log;
  WindowPresenter p(std::make_unique<FakeGl>(&log));
  int window = 0;
  uint8_t px[4] = {};
  ASSERT_TRUE(p.Present(&window, px, 1, 1, false).ok);
  p.Release();
  p.Release();
  EXPECT_FALSE(p.connected());
  EXPECT_EQ(log.ev, (std::vector<std::string>{"open", "draw 1x1", "close"}));
}

TEST(WindowPresenter, DestructorReleasesTheWindow) {
  Log log;
  {
    WindowPresenter p(std::make_unique<FakeGl>(&log));
    int window = 0;
    uint8_t px[4] = {};
    ASSERT_TRUE(p.Present(&window, px, 1, 1, false).ok);
  }
  ASSERT_FALSE(log.ev.empty());
  EXPECT_EQ(log.ev.back(), "close");
}

TEST(WindowPresenter, PresentAfterReleaseReconnects) {
  Log log;
  WindowPresenter p(std::make_unique<FakeGl>(&log));
  int window = 0;
  uint8_t px[4] = {};
  ASSERT_TRUE(p.Present(&window, px, 1, 1, false).ok);
  p.Release();
  ASSERT_TRUE(p.Present(&window, px, 1, 1, false).ok);
  EXPECT_EQ(log.ev, (std::vector<std::string>{"open", "draw 1x1", "close",
                                              "open", "draw 1x1"}));
}

TEST(WindowPresenter, FailedOpenReportsAndStaysDisconnected) {
  Log log;
  WindowPresenter p(std::make_unique<FakeGl>(&log, false));
  int window = 0;
  uint8_t px[4] = {};
  auto st = p.Present(&window, px, 1, 1, false);
  EXPECT_FALSE(st.ok);
  EXPECT_FALSE(p.connected());
  EXPECT_EQ(log.ev, (std::vector<std::string>{"open"}));
}

TEST(WindowPresenter, NoWindowIsAnError) {
  Log log;
  WindowPresenter p(std::make_unique<FakeGl>(&log));
  uint8_t px[4] = {};
  EXPECT_FALSE(p.Present(nullptr, px, 1, 1, false).ok);
  EXPECT_TRUE(log.ev.empty());
}

TEST(SurfaceHandOver, ClosesTheOldRendererBeforeTheNextOneOpens) {
  Log log;
  std::unique_ptr<FakeRenderer> slot = std::make_unique<FakeRenderer>(&log, "ffmpeg");
  log.ev.clear();
  auto next = HandOver(slot, [&] {
    return std::make_unique<FakeRenderer>(&log, "mediacodec");
  });
  ASSERT_TRUE(next);
  EXPECT_EQ(slot, nullptr);
  EXPECT_EQ(log.ev, (std::vector<std::string>{"close ffmpeg", "make mediacodec"}));
}

TEST(SurfaceHandOver, EmptySlotJustMakesTheRenderer) {
  Log log;
  std::unique_ptr<FakeRenderer> slot;
  auto next = HandOver(slot, [&] {
    return std::make_unique<FakeRenderer>(&log, "mediacodec");
  });
  ASSERT_TRUE(next);
  EXPECT_EQ(log.ev, (std::vector<std::string>{"make mediacodec"}));
}

TEST(SurfaceHandOver, FailedFactoryStillLeavesTheOldRendererClosed) {
  Log log;
  std::unique_ptr<FakeRenderer> slot = std::make_unique<FakeRenderer>(&log, "ffmpeg");
  log.ev.clear();
  auto next = HandOver(slot, [&]() -> std::unique_ptr<FakeRenderer> {
    return nullptr;
  });
  EXPECT_EQ(next, nullptr);
  EXPECT_EQ(slot, nullptr);
  EXPECT_EQ(log.ev, (std::vector<std::string>{"close ffmpeg"}));
}
