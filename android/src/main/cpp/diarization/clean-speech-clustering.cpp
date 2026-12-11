#include "clean-speech-clustering.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace sherpaonnx::diarization {
namespace {

void NormalizeRow(float* row, int32_t num_cols) {
  double sum_sq = 0.0;
  for (int32_t c = 0; c < num_cols; ++c) {
    sum_sq += static_cast<double>(row[c]) * row[c];
  }
  if (sum_sq <= 0.0) {
    return;
  }
  const double norm = std::sqrt(sum_sq);
  for (int32_t c = 0; c < num_cols; ++c) {
    row[c] = static_cast<float>(row[c] / norm);
  }
}

double Dot(const float* a, const float* b, int32_t dim) {
  double dot = 0.0;
  for (int32_t i = 0; i < dim; ++i) {
    dot += static_cast<double>(a[i]) * b[i];
  }
  return dot;
}

}  // namespace

std::vector<int32_t> ClusterWithCleanSpeechFilter(
    const AgglomerativeClusterer& clusterer, float* features, int32_t num_rows,
    int32_t num_cols,
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_samples, int32_t window_size,
    std::vector<float>* silhouettes) {
  if (features == nullptr || num_rows <= 0 || num_cols <= 0) {
    return clusterer.Cluster(features, num_rows, num_cols, silhouettes);
  }

  const int32_t min_samples = static_cast<int32_t>(0.2 * window_size);
  std::vector<int32_t> keep;
  for (int32_t i = 0; i != num_rows; ++i) {
    int32_t clean = 0;
    if (static_cast<size_t>(i) < sample_ranges.size()) {
      for (const auto& r : sample_ranges[static_cast<size_t>(i)]) {
        clean += std::max(0, std::min(r.end, num_samples) - r.start);
      }
    }
    if (clean >= min_samples) {
      keep.push_back(i);
    }
  }

  const int32_t num_keep = static_cast<int32_t>(keep.size());
  if (num_keep == num_rows ||
      num_keep <= std::max(2, clusterer.config().num_clusters)) {
    return clusterer.Cluster(features, num_rows, num_cols, silhouettes);
  }

  const size_t cols = static_cast<size_t>(num_cols);
  for (int32_t i = 0; i != num_rows; ++i) {
    NormalizeRow(features + static_cast<size_t>(i) * cols, num_cols);
  }

  std::vector<float> kept(static_cast<size_t>(num_keep) * cols);
  for (int32_t i = 0; i != num_keep; ++i) {
    const float* src = features + static_cast<size_t>(keep[i]) * cols;
    std::copy(src, src + cols, kept.begin() + static_cast<size_t>(i) * cols);
  }

  std::vector<float> kept_silhouettes;
  const std::vector<int32_t> kept_labels = clusterer.Cluster(
      kept.data(), num_keep, num_cols,
      silhouettes != nullptr ? &kept_silhouettes : nullptr);

  const int32_t num_clusters =
      *std::max_element(kept_labels.begin(), kept_labels.end()) + 1;
  std::vector<float> sums(static_cast<size_t>(num_clusters) * cols, 0.f);
  std::vector<float> counts(static_cast<size_t>(num_clusters), 0.f);
  for (int32_t i = 0; i != num_keep; ++i) {
    float* sum = sums.data() + static_cast<size_t>(kept_labels[i]) * cols;
    const float* row = kept.data() + static_cast<size_t>(i) * cols;
    for (size_t d = 0; d != cols; ++d) {
      sum[d] += row[d];
    }
    counts[static_cast<size_t>(kept_labels[i])] += 1.f;
  }

  // Unit-length centroids for the nearest-centroid assignment.
  std::vector<float> centroids = sums;
  for (int32_t c = 0; c != num_clusters; ++c) {
    NormalizeRow(centroids.data() + static_cast<size_t>(c) * cols, num_cols);
  }

  std::vector<int32_t> labels(static_cast<size_t>(num_rows), 0);
  for (int32_t i = 0; i != num_rows; ++i) {
    const float* row = features + static_cast<size_t>(i) * cols;
    double best = -std::numeric_limits<double>::infinity();
    for (int32_t c = 0; c != num_clusters; ++c) {
      const double sim =
          Dot(row, centroids.data() + static_cast<size_t>(c) * cols, num_cols);
      if (sim > best) {
        best = sim;
        labels[static_cast<size_t>(i)] = c;
      }
    }
  }

  const bool with_silhouettes = silhouettes != nullptr && !kept_silhouettes.empty();
  if (silhouettes != nullptr) {
    silhouettes->clear();
  }
  if (with_silhouettes) {
    silhouettes->assign(static_cast<size_t>(num_rows), kUnavailableConfidence);
    std::vector<double> distance(static_cast<size_t>(num_clusters));
    for (int32_t i = 0; num_clusters > 1 && i != num_rows; ++i) {
      const float* row = features + static_cast<size_t>(i) * cols;
      // Mean cosine distance from the embedding to the members of each cluster.
      for (int32_t c = 0; c != num_clusters; ++c) {
        distance[static_cast<size_t>(c)] =
            1.0 - Dot(row, sums.data() + static_cast<size_t>(c) * cols, num_cols) /
                      counts[static_cast<size_t>(c)];
      }
      const int32_t own = labels[static_cast<size_t>(i)];
      const double a = distance[static_cast<size_t>(own)];
      double b = std::numeric_limits<double>::infinity();
      for (int32_t c = 0; c != num_clusters; ++c) {
        if (c != own) {
          b = std::min(b, distance[static_cast<size_t>(c)]);
        }
      }
      const double denom = std::max(a, b);
      (*silhouettes)[static_cast<size_t>(i)] =
          denom > 0 ? static_cast<float>((b - a) / denom) : 0.f;
    }
  }

  for (int32_t i = 0; i != num_keep; ++i) {
    labels[static_cast<size_t>(keep[i])] = kept_labels[static_cast<size_t>(i)];
    if (with_silhouettes) {
      (*silhouettes)[static_cast<size_t>(keep[i])] =
          kept_silhouettes[static_cast<size_t>(i)];
    }
  }
  return labels;
}

}  // namespace sherpaonnx::diarization
