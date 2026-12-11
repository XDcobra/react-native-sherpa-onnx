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

// Rows with enough clean speech; the filter applies only when this is a proper subset that is
// larger than max(2, num_clusters).
std::vector<int32_t> KeptRows(
    const std::vector<std::vector<SampleRange>>& sample_ranges, int32_t num_rows,
    int32_t num_samples, int32_t window_size, float min_active_ratio,
    int32_t num_clusters) {
  const double ratio = std::min(1.0, std::max(0.0, static_cast<double>(min_active_ratio)));
  const int32_t min_samples = static_cast<int32_t>(ratio * window_size);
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
  if (num_keep == num_rows || num_keep <= std::max(2, num_clusters)) {
    keep.clear();
    for (int32_t i = 0; i != num_rows; ++i) {
      keep.push_back(i);
    }
  }
  return keep;
}

}  // namespace

std::vector<uint8_t> SelectClusteredRows(
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_rows, int32_t num_samples, int32_t window_size,
    float min_active_ratio, int32_t num_clusters) {
  std::vector<uint8_t> mask(static_cast<size_t>(std::max(0, num_rows)), 0);
  for (int32_t i : KeptRows(sample_ranges, num_rows, num_samples, window_size,
                            min_active_ratio, num_clusters)) {
    mask[static_cast<size_t>(i)] = 1;
  }
  return mask;
}

std::vector<float> ComputeLabelCentroids(
    const float* features, int32_t num_rows, int32_t num_cols,
    const std::vector<int32_t>& labels, const std::vector<uint8_t>& clustered_rows,
    int32_t num_labels, std::vector<uint8_t>* present) {
  const size_t cols = static_cast<size_t>(std::max(0, num_cols));
  std::vector<float> out(static_cast<size_t>(std::max(0, num_labels)) * cols, 0.f);
  if (present != nullptr) {
    present->assign(static_cast<size_t>(std::max(0, num_labels)), 0);
  }
  if (features == nullptr || num_rows <= 0 || num_cols <= 0 || num_labels <= 0) {
    return out;
  }
  std::vector<float> row(cols);
  std::vector<int32_t> kept_count(static_cast<size_t>(num_labels), 0);
  std::vector<int32_t> all_count(static_cast<size_t>(num_labels), 0);
  std::vector<float> all_sum(out.size(), 0.f);
  for (int32_t i = 0; i != num_rows; ++i) {
    const int32_t c =
        static_cast<size_t>(i) < labels.size() ? labels[static_cast<size_t>(i)] : -1;
    if (c < 0 || c >= num_labels) {
      continue;
    }
    std::copy(features + static_cast<size_t>(i) * cols,
              features + (static_cast<size_t>(i) + 1) * cols, row.begin());
    NormalizeRow(row.data(), num_cols);
    float* all = all_sum.data() + static_cast<size_t>(c) * cols;
    for (size_t d = 0; d != cols; ++d) {
      all[d] += row[d];
    }
    all_count[static_cast<size_t>(c)] += 1;
    const size_t iu = static_cast<size_t>(i);
    if (iu < clustered_rows.size() && clustered_rows[iu] != 0) {
      float* kept = out.data() + static_cast<size_t>(c) * cols;
      for (size_t d = 0; d != cols; ++d) {
        kept[d] += row[d];
      }
      kept_count[static_cast<size_t>(c)] += 1;
    }
  }
  for (int32_t c = 0; c != num_labels; ++c) {
    const size_t cu = static_cast<size_t>(c);
    const bool use_kept = kept_count[cu] > 0;
    const int32_t n = use_kept ? kept_count[cu] : all_count[cu];
    if (n <= 0) {
      continue;
    }
    float* dst = out.data() + cu * cols;
    const float* src = use_kept ? dst : all_sum.data() + cu * cols;
    for (size_t d = 0; d != cols; ++d) {
      dst[d] = src[d] / static_cast<float>(n);
    }
    NormalizeRow(dst, num_cols);
    if (present != nullptr) {
      (*present)[cu] = 1;
    }
  }
  return out;
}

std::vector<int32_t> ClusterWithCleanSpeechFilter(
    const AgglomerativeClusterer& clusterer, float* features, int32_t num_rows,
    int32_t num_cols,
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_samples, int32_t window_size, float min_active_ratio,
    std::vector<float>* silhouettes, std::vector<uint8_t>* clustered_rows) {
  if (clustered_rows != nullptr) {
    clustered_rows->assign(static_cast<size_t>(std::max(0, num_rows)), 1);
  }
  if (features == nullptr || num_rows <= 0 || num_cols <= 0) {
    return clusterer.Cluster(features, num_rows, num_cols, silhouettes);
  }

  const std::vector<int32_t> keep =
      KeptRows(sample_ranges, num_rows, num_samples, window_size, min_active_ratio,
               clusterer.config().num_clusters);
  const int32_t num_keep = static_cast<int32_t>(keep.size());
  if (num_keep == num_rows) {
    return clusterer.Cluster(features, num_rows, num_cols, silhouettes);
  }

  if (clustered_rows != nullptr) {
    std::fill(clustered_rows->begin(), clustered_rows->end(), 0);
    for (int32_t i : keep) {
      (*clustered_rows)[static_cast<size_t>(i)] = 1;
    }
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

  const bool with_silhouettes =
      silhouettes != nullptr && !kept_silhouettes.empty();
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
