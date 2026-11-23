// Test isolation for the process-wide CodecCatalog.
//
// The catalog is a singleton that production code fills once at startup. Tests
// register fake or bundled providers in it (RegisterFake*ForTest,
// RegisterBundledVideoSw*, direct Register calls). Without a restore the
// providers outlive their suite, and a later suite using the default policy
// picks up a fake decoder and feeds it real packets.
//
// Linking this file into a host test binary installs a gtest listener that
// snapshots the catalog before every test and restores it afterwards, so no
// test or fixture needs to clean up after itself. It relies on gtest_main (or
// any main that runs after static initialisation) and has no public API.

#include <memory>
#include <vector>

#include <gtest/gtest.h>

#include "codec/CodecCatalog.h"

namespace {

class CodecCatalogIsolation : public ::testing::EmptyTestEventListener {
 public:
  void OnTestStart(const ::testing::TestInfo&) override {
    saved_ = sherpa_onnx::codec::CodecCatalog::Instance().All();
  }
  void OnTestEnd(const ::testing::TestInfo&) override {
    sherpa_onnx::codec::CodecCatalog::Instance().ReplaceAll(std::move(saved_));
    saved_.clear();
  }

 private:
  std::vector<sherpa_onnx::codec::Provider> saved_;
};

const bool kInstalled = [] {
  ::testing::UnitTest::GetInstance()->listeners().Append(
      new CodecCatalogIsolation());
  return true;
}();

}  // namespace
