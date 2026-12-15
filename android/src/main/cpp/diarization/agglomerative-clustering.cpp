#include "agglomerative-clustering.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <new>

namespace sherpaonnx::diarization {
namespace {

void NormalizeRows(float* features, int32_t num_rows, int32_t num_cols) {
  for (int32_t r = 0; r < num_rows; ++r) {
    float* row =
        features + static_cast<size_t>(r) * static_cast<size_t>(num_cols);
    double sum_sq = 0.0;
    for (int32_t c = 0; c < num_cols; ++c) {
      sum_sq += static_cast<double>(row[c]) * row[c];
    }
    const double norm = std::sqrt(std::max(sum_sq, 1e-12));
    for (int32_t c = 0; c < num_cols; ++c) {
      row[c] = static_cast<float>(row[c] / norm);
    }
  }
}

double CosineDissimilarity(const float* a, const float* b, int32_t dim) {
  double dot = 0.0;
  for (int32_t i = 0; i < dim; ++i) {
    dot += static_cast<double>(a[i]) * b[i];
  }
  double d = 1.0 - dot;
  if (d < 0.0) {
    d = 0.0;
  }
  return d;
}

size_t CondensedIndex(int32_t n, int32_t i, int32_t j) {
  return static_cast<size_t>(n) * static_cast<size_t>(i) -
         static_cast<size_t>(i) * static_cast<size_t>(i + 1) / 2 +
         static_cast<size_t>(j - i - 1);
}

struct Merge {
  int32_t left = 0;
  int32_t right = 0;
  double height = 0.0;
};

std::vector<Merge> LinkageComplete(const std::vector<double>& dist, int32_t n) {
  std::vector<Merge> merges;
  merges.reserve(static_cast<size_t>(std::max(0, n - 1)));
  if (n <= 1) {
    return merges;
  }

  // Logical ids keep increasing for the dendrogram. Only active clusters need
  // distance rows, so each merge reuses the left child's slot.
  struct Cluster {
    int32_t id;
    int32_t slot;
  };
  std::vector<Cluster> active;
  active.reserve(static_cast<size_t>(n));
  const size_t stride = static_cast<size_t>(n);
  std::vector<double> cluster_dist(stride * stride);
  auto at = [&](int32_t i, int32_t j) -> double& {
    return cluster_dist[static_cast<size_t>(i) * stride + static_cast<size_t>(j)];
  };

  for (int32_t i = 0; i < n; ++i) {
    active.push_back({i, i});
    for (int32_t j = i + 1; j < n; ++j) {
      const double d = dist[CondensedIndex(n, i, j)];
      at(i, j) = d;
      at(j, i) = d;
    }
  }

  int32_t next_id = n;
  while (active.size() > 1) {
    double best = std::numeric_limits<double>::infinity();
    size_t best_a = 0;
    size_t best_b = 1;
    // Erasing both children and appending the next id keeps active sorted
    // by id. The first minimum is therefore the lexicographically first pair,
    // independent of slot reuse.
    for (size_t a = 0; a < active.size(); ++a) {
      const double* row = cluster_dist.data() + static_cast<size_t>(active[a].slot) * stride;
      for (size_t b = a + 1; b < active.size(); ++b) {
        const double d = row[active[b].slot];
        if (d < best) {
          best = d;
          best_a = a;
          best_b = b;
        }
      }
    }

    const Cluster left = active[best_a];
    const Cluster right = active[best_b];
    merges.push_back({left.id, right.id, best});

    for (const Cluster other : active) {
      if (other.slot == left.slot || other.slot == right.slot) {
        continue;
      }
      const double d = std::max(at(other.slot, left.slot), at(other.slot, right.slot));
      at(left.slot, other.slot) = d;
      at(other.slot, left.slot) = d;
    }

    if (best_a > best_b) {
      std::swap(best_a, best_b);
    }
    active.erase(active.begin() + static_cast<std::ptrdiff_t>(best_b));
    active.erase(active.begin() + static_cast<std::ptrdiff_t>(best_a));
    active.push_back({next_id++, left.slot});
  }

  return merges;
}

std::vector<int32_t> AssignLabelsFromParents(
    const std::vector<int32_t>& parent, int32_t n) {
  auto find = [&](int32_t x) {
    while (parent[static_cast<size_t>(x)] != x) {
      x = parent[static_cast<size_t>(x)];
    }
    return x;
  };

  std::vector<int32_t> root_of(static_cast<size_t>(n));
  for (int32_t i = 0; i < n; ++i) {
    root_of[static_cast<size_t>(i)] = find(i);
  }
  std::vector<int32_t> unique = root_of;
  std::sort(unique.begin(), unique.end());
  unique.erase(std::unique(unique.begin(), unique.end()), unique.end());

  std::vector<int32_t> labels(static_cast<size_t>(n));
  for (int32_t i = 0; i < n; ++i) {
    const auto it = std::lower_bound(unique.begin(), unique.end(),
                                     root_of[static_cast<size_t>(i)]);
    labels[static_cast<size_t>(i)] =
        static_cast<int32_t>(it - unique.begin());
  }
  return labels;
}

std::vector<int32_t> CutreeK(const std::vector<Merge>& merges, int32_t n,
                             int32_t k) {
  if (n <= 0) {
    return {};
  }
  if (n == 1) {
    return {0};
  }
  k = std::max(1, std::min(k, n));

  std::vector<int32_t> parent(static_cast<size_t>(2 * n));
  std::iota(parent.begin(), parent.end(), 0);

  auto find = [&](int32_t x) {
    while (parent[static_cast<size_t>(x)] != x) {
      parent[static_cast<size_t>(x)] =
          parent[static_cast<size_t>(parent[static_cast<size_t>(x)])];
      x = parent[static_cast<size_t>(x)];
    }
    return x;
  };

  const int32_t merges_to_apply = n - k;
  for (int32_t i = 0;
       i < merges_to_apply && i < static_cast<int32_t>(merges.size()); ++i) {
    const int32_t a = find(merges[static_cast<size_t>(i)].left);
    const int32_t b = find(merges[static_cast<size_t>(i)].right);
    const int32_t new_id = n + i;
    parent[static_cast<size_t>(a)] = new_id;
    parent[static_cast<size_t>(b)] = new_id;
    parent[static_cast<size_t>(new_id)] = new_id;
  }

  return AssignLabelsFromParents(parent, n);
}

std::vector<int32_t> CutreeCdist(const std::vector<Merge>& merges, int32_t n,
                                 double threshold) {
  if (n <= 0) {
    return {};
  }
  if (n == 1) {
    return {0};
  }

  std::vector<int32_t> parent(static_cast<size_t>(2 * n));
  std::iota(parent.begin(), parent.end(), 0);

  auto find = [&](int32_t x) {
    while (parent[static_cast<size_t>(x)] != x) {
      parent[static_cast<size_t>(x)] =
          parent[static_cast<size_t>(parent[static_cast<size_t>(x)])];
      x = parent[static_cast<size_t>(x)];
    }
    return x;
  };

  for (int32_t i = 0; i < static_cast<int32_t>(merges.size()); ++i) {
    if (merges[static_cast<size_t>(i)].height > threshold) {
      break;
    }
    const int32_t a = find(merges[static_cast<size_t>(i)].left);
    const int32_t b = find(merges[static_cast<size_t>(i)].right);
    const int32_t new_id = n + i;
    parent[static_cast<size_t>(a)] = new_id;
    parent[static_cast<size_t>(b)] = new_id;
    parent[static_cast<size_t>(new_id)] = new_id;
  }

  return AssignLabelsFromParents(parent, n);
}

// Per-point silhouette coefficients using the condensed cosine-dissimilarity
// matrix. Mirrors upstream sherpa-onnx FastClustering::ComputeSilhouettes.
void ComputeSilhouettes(const std::vector<double>& distance,
                        const std::vector<int32_t>& labels, int32_t num_rows,
                        std::vector<float>* silhouettes) {
  if (silhouettes == nullptr || labels.empty() || num_rows <= 0) {
    return;
  }
  const int32_t num_clusters =
      *std::max_element(labels.begin(), labels.end()) + 1;
  if (num_clusters <= 0) {
    silhouettes->assign(static_cast<size_t>(num_rows),
                        kUnavailableConfidence);
    return;
  }

  const size_t total_elements =
      static_cast<size_t>(num_rows) * static_cast<size_t>(num_clusters);
  std::vector<double> sum(total_elements, 0.0);
  std::vector<int32_t> count(total_elements, 0);

  size_t distance_matrix_index = 0;
  for (int32_t row_index = 0; row_index != num_rows; ++row_index) {
    const size_t row_offset =
        static_cast<size_t>(row_index) * static_cast<size_t>(num_clusters);
    for (int32_t col_index = row_index + 1; col_index != num_rows;
         ++col_index, ++distance_matrix_index) {
      const double pair_distance =
          distance[static_cast<size_t>(distance_matrix_index)];
      const int32_t row_point_cluster =
          labels[static_cast<size_t>(row_index)];
      const int32_t col_point_cluster =
          labels[static_cast<size_t>(col_index)];
      const size_t col_offset =
          static_cast<size_t>(col_index) * static_cast<size_t>(num_clusters);

      sum[row_offset + static_cast<size_t>(col_point_cluster)] +=
          pair_distance;
      count[row_offset + static_cast<size_t>(col_point_cluster)] += 1;

      sum[col_offset + static_cast<size_t>(row_point_cluster)] +=
          pair_distance;
      count[col_offset + static_cast<size_t>(row_point_cluster)] += 1;
    }
  }

  silhouettes->assign(static_cast<size_t>(num_rows), 0.0f);
  for (int32_t row_index = 0; row_index != num_rows; ++row_index) {
    const int32_t row_point_cluster =
        labels[static_cast<size_t>(row_index)];
    const size_t base =
        static_cast<size_t>(row_index) * static_cast<size_t>(num_clusters);

    const int32_t own_count =
        count[base + static_cast<size_t>(row_point_cluster)];
    if (own_count == 0) {
      // Singleton cluster → silhouette 0.
      continue;
    }

    const double a =
        sum[base + static_cast<size_t>(row_point_cluster)] / own_count;
    double b = std::numeric_limits<double>::infinity();

    for (int32_t cluster_index = 0; cluster_index != num_clusters;
         ++cluster_index) {
      if (cluster_index == row_point_cluster) {
        continue;
      }
      const int32_t neighbor_count =
          count[base + static_cast<size_t>(cluster_index)];
      if (neighbor_count == 0) {
        continue;
      }
      const double mean =
          sum[base + static_cast<size_t>(cluster_index)] / neighbor_count;
      if (mean < b) {
        b = mean;
      }
    }

    if (!std::isfinite(b)) {
      (*silhouettes)[static_cast<size_t>(row_index)] =
          kUnavailableConfidence;
      continue;
    }

    const double denom = std::max(a, b);
    (*silhouettes)[static_cast<size_t>(row_index)] =
        denom > 0 ? static_cast<float>((b - a) / denom) : 0.0f;
  }
}

}  // namespace

AgglomerativeClusterer::AgglomerativeClusterer(ClusteringConfig config)
    : config_(config) {}

void AgglomerativeClusterer::setConfig(ClusteringConfig config) {
  config_ = config;
}

std::vector<int32_t> AgglomerativeClusterer::Cluster(
    float* features, int32_t num_rows, int32_t num_cols,
    std::vector<float>* silhouettes) const {
  if (silhouettes != nullptr) {
    silhouettes->clear();
  }

  if (features == nullptr || num_rows <= 0 || num_cols <= 0) {
    return {};
  }
  if (num_rows == 1) {
    if (silhouettes != nullptr && config_.compute_confidence) {
      silhouettes->assign(1, 0.0f);
    }
    return {0};
  }

  // Check the largest distance matrix before either size_t product (32-bit
  // targets) and keep the dendrogram's 2*n parent indices representable.
  const size_t rows = static_cast<size_t>(num_rows);
  if (rows > std::vector<double>().max_size() / rows ||
      num_rows > std::numeric_limits<int32_t>::max() / 2) {
    throw std::bad_alloc();
  }
  NormalizeRows(features, num_rows, num_cols);

  const size_t condensed_n =
      static_cast<size_t>(num_rows) * static_cast<size_t>(num_rows - 1) / 2;
  std::vector<double> dist(condensed_n);
  for (int32_t i = 0; i < num_rows; ++i) {
    const float* ri =
        features + static_cast<size_t>(i) * static_cast<size_t>(num_cols);
    for (int32_t j = i + 1; j < num_rows; ++j) {
      const float* rj =
          features + static_cast<size_t>(j) * static_cast<size_t>(num_cols);
      dist[CondensedIndex(num_rows, i, j)] =
          CosineDissimilarity(ri, rj, num_cols);
    }
  }

  auto merges = LinkageComplete(dist, num_rows);
  std::vector<int32_t> labels;
  if (config_.num_clusters > 0) {
    labels = CutreeK(merges, num_rows, config_.num_clusters);
  } else {
    labels =
        CutreeCdist(merges, num_rows, static_cast<double>(config_.threshold));
  }

  if (silhouettes != nullptr && config_.compute_confidence &&
      !labels.empty()) {
    ComputeSilhouettes(dist, labels, num_rows, silhouettes);
  }
  return labels;
}

}  // namespace sherpaonnx::diarization
