#include "clean-speech-clustering.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <vector>

using namespace sherpaonnx::diarization;

namespace {

constexpr int32_t kWindow = 1000;  // 20% = 200 samples
constexpr int32_t kNumSamples = 100000;

std::vector<SampleRange> Ranges(int32_t clean_samples) {
  return {{0, clean_samples}};
}

}  // namespace

// Two clean speakers in orthogonal directions plus two short, noisy rows that sit closer to the
// other speaker's centroid than their own chunk would suggest.
TEST(DiarizationCleanSpeechClustering, ShortRowsGoToNearestCentroidNotIntoClustering) {
  ClusteringConfig cfg;
  cfg.num_clusters = -1;
  cfg.threshold = 0.5f;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> f = {
      1.f,   0.f,   // 0 clean A
      0.98f, 0.1f,  // 1 clean A
      0.f,   1.f,   // 2 clean B
      0.1f,  0.98f, // 3 clean B
      0.9f,  0.4f,  // 4 short, near A
      0.3f,  0.8f,  // 5 short, near B
  };
  std::vector<std::vector<SampleRange>> ranges = {
      Ranges(500), Ranges(500), Ranges(500), Ranges(500), Ranges(50), Ranges(199)};
  auto labels = ClusterWithCleanSpeechFilter(clusterer, f.data(), 6, 2, ranges,
                                             kNumSamples, kWindow);
  ASSERT_EQ(labels.size(), 6u);
  EXPECT_EQ(labels[0], labels[1]);
  EXPECT_EQ(labels[2], labels[3]);
  EXPECT_NE(labels[0], labels[2]);
  EXPECT_EQ(labels[4], labels[0]);
  EXPECT_EQ(labels[5], labels[2]);
}

// A short row far from every kept row would form its own cluster when clustered; the filter
// keeps the cluster count at the number the clean rows give.
TEST(DiarizationCleanSpeechClustering, OutlierShortRowDoesNotCreateCluster) {
  ClusteringConfig cfg;
  cfg.threshold = 0.5f;
  AgglomerativeClusterer clusterer(cfg);
  // 5 rows, dim 3: three clean (A, A, B), one clean B, one short outlier along the third axis.
  std::vector<float> f = {1.f, 0.f, 0.f, 0.95f, 0.05f, 0.f, 0.f, 1.f, 0.f, 0.05f, 0.95f, 0.f, 0.f, 0.f, 1.f};
  std::vector<float> plain = f;
  std::vector<std::vector<SampleRange>> ranges = {Ranges(500), Ranges(500), Ranges(500),
                                                  Ranges(500), Ranges(10)};
  auto without = clusterer.Cluster(plain.data(), 5, 3);
  int32_t max_without = *std::max_element(without.begin(), without.end());
  EXPECT_EQ(max_without, 2);  // clustered alone: three clusters

  auto labels = ClusterWithCleanSpeechFilter(clusterer, f.data(), 5, 3, ranges,
                                             kNumSamples, kWindow);
  int32_t max_with = *std::max_element(labels.begin(), labels.end());
  EXPECT_EQ(max_with, 1);  // two clusters, the outlier joined one of them
}

TEST(DiarizationCleanSpeechClustering, AllRowsPassMatchesPlainClustering) {
  ClusteringConfig cfg;
  cfg.threshold = 0.5f;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> a = {1.f, 0.f, 0.95f, 0.05f, 0.f, 1.f, 0.05f, 0.95f};
  std::vector<float> b = a;
  std::vector<std::vector<SampleRange>> ranges(4, Ranges(400));
  auto filtered = ClusterWithCleanSpeechFilter(clusterer, a.data(), 4, 2, ranges,
                                               kNumSamples, kWindow);
  EXPECT_EQ(filtered, clusterer.Cluster(b.data(), 4, 2));
}

TEST(DiarizationCleanSpeechClustering, TooFewCleanRowsClustersEverything) {
  ClusteringConfig cfg;
  cfg.threshold = 0.5f;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> a = {1.f, 0.f, 0.95f, 0.05f, 0.f, 1.f, 0.05f, 0.95f};
  std::vector<float> b = a;
  // two clean rows: not more than max(2, num_clusters)
  std::vector<std::vector<SampleRange>> ranges = {Ranges(400), Ranges(400), Ranges(10), Ranges(10)};
  auto filtered = ClusterWithCleanSpeechFilter(clusterer, a.data(), 4, 2, ranges,
                                               kNumSamples, kWindow);
  EXPECT_EQ(filtered, clusterer.Cluster(b.data(), 4, 2));
}

TEST(DiarizationCleanSpeechClustering, NumClustersGivenRaisesTheKeepFloor) {
  ClusteringConfig cfg;
  cfg.num_clusters = 3;
  AgglomerativeClusterer clusterer(cfg);
  // 5 rows, 3 clean: 3 <= max(2, 3) so everything is clustered together.
  std::vector<float> a = {1.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 1.f, 0.9f, 0.1f, 0.f, 0.f, 0.9f, 0.1f};
  std::vector<float> b = a;
  std::vector<std::vector<SampleRange>> ranges = {Ranges(400), Ranges(400), Ranges(400), Ranges(10), Ranges(10)};
  auto filtered = ClusterWithCleanSpeechFilter(clusterer, a.data(), 5, 3, ranges,
                                               kNumSamples, kWindow);
  EXPECT_EQ(filtered, clusterer.Cluster(b.data(), 5, 3));
}

TEST(DiarizationCleanSpeechClustering, RangesAreClampedToAudioLength) {
  ClusteringConfig cfg;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> a = {1.f, 0.f, 0.f, 1.f, 1.f, 0.f, 0.f, 1.f};
  // Range reaches past the audio end: only 100 samples count, below the 200 minimum.
  std::vector<std::vector<SampleRange>> ranges = {Ranges(400), Ranges(400), Ranges(400),
                                                  {{900, 5000}}};
  auto labels = ClusterWithCleanSpeechFilter(clusterer, a.data(), 4, 2, ranges, 1000, kWindow);
  // 3 clean rows (> 2) so the filter path runs: row 3 is assigned to a centroid.
  ASSERT_EQ(labels.size(), 4u);
  EXPECT_EQ(labels[3], labels[1]);
}

TEST(DiarizationCleanSpeechClustering, SilhouettesCoverAssignedRows) {
  ClusteringConfig cfg;
  cfg.threshold = 0.5f;
  cfg.compute_confidence = true;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> f = {1.f, 0.f, 0.98f, 0.1f, 0.f, 1.f, 0.1f, 0.98f, 0.9f, 0.4f, 0.3f, 0.8f};
  std::vector<std::vector<SampleRange>> ranges = {Ranges(500), Ranges(500), Ranges(500),
                                                  Ranges(500), Ranges(50),  Ranges(50)};
  std::vector<float> sil;
  auto labels = ClusterWithCleanSpeechFilter(clusterer, f.data(), 6, 2, ranges,
                                             kNumSamples, kWindow, &sil);
  ASSERT_EQ(labels.size(), 6u);
  ASSERT_EQ(sil.size(), 6u);
  for (float s : sil) {
    EXPECT_GE(s, -1.f);
    EXPECT_LE(s, 1.f);
  }
  EXPECT_GT(sil[4], 0.f);
  EXPECT_GT(sil[5], 0.f);
}

TEST(DiarizationCleanSpeechClustering, SingleClusterAssignedRowsAreUnavailableConfidence) {
  ClusteringConfig cfg;
  cfg.threshold = 0.5f;
  cfg.compute_confidence = true;
  AgglomerativeClusterer clusterer(cfg);
  std::vector<float> f = {1.f, 0.f, 0.99f, 0.05f, 0.98f, 0.1f, 0.97f, 0.1f, 0.9f, 0.3f};
  std::vector<std::vector<SampleRange>> ranges = {Ranges(500), Ranges(500), Ranges(500),
                                                  Ranges(500), Ranges(5)};
  std::vector<float> sil;
  auto labels = ClusterWithCleanSpeechFilter(clusterer, f.data(), 5, 2, ranges,
                                             kNumSamples, kWindow, &sil);
  ASSERT_EQ(sil.size(), 5u);
  EXPECT_EQ(labels[4], labels[0]);
  EXPECT_FLOAT_EQ(sil[4], kUnavailableConfidence);
}
