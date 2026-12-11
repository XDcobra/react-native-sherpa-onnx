#ifndef SHERPA_ONNX_DIARIZATION_CLEAN_SPEECH_CLUSTERING_H
#define SHERPA_ONNX_DIARIZATION_CLEAN_SPEECH_CLUSTERING_H

#include "agglomerative-clustering.h"
#include "diarization-types.h"

#include <cstdint>
#include <vector>

namespace sherpaonnx::diarization {

/**
 * Clusters speaker embeddings the way upstream sherpa-onnx does since #4240.
 *
 * An embedding computed from little clean (single-speaker) speech is not reliable, and a few of
 * them can take a whole cluster. Only the rows whose chunk has at least \p min_active_ratio of
 * the segmentation window as clean speech are clustered (upstream default 0.2); every other row
 * is assigned to the cluster whose centroid is closest (cosine). When every row passes, or no
 * more than max(2, num_clusters) rows pass, all rows are clustered together. A ratio of 0
 * disables the filter (plain clustering of all rows).
 *
 * \p features row-major (num_rows x num_cols), modified in place (row normalize).
 * \p sample_ranges clean-speech sample ranges of every row (aligned with the rows).
 * \p num_samples length of the audio the ranges refer to; ranges are clamped to it.
 * \p window_size segmentation window length in samples.
 * \p min_active_ratio minimum clean-speech share of the window, clamped to [0, 1].
 * \p silhouettes optional, as in AgglomerativeClusterer::Cluster. Rows that were assigned to a
 * centroid get the silhouette against the mean cosine distance to the members of each cluster.
 * \p clustered_rows optional out: per row 1 when it took part in the clustering, 0 when it was
 * only assigned to a centroid (the same mask as SelectClusteredRows).
 * Returns one label per row.
 */
std::vector<int32_t> ClusterWithCleanSpeechFilter(
    const AgglomerativeClusterer& clusterer, float* features, int32_t num_rows,
    int32_t num_cols,
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_samples, int32_t window_size, float min_active_ratio,
    std::vector<float>* silhouettes = nullptr,
    std::vector<uint8_t>* clustered_rows = nullptr);

/**
 * The rows ClusterWithCleanSpeechFilter clusters (1) and the rows it only assigns (0). All 1
 * when the filter does not apply (every row passes, too few pass, or \p min_active_ratio is 0).
 */
std::vector<uint8_t> SelectClusteredRows(
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_rows, int32_t num_samples, int32_t window_size,
    float min_active_ratio, int32_t num_clusters);

/**
 * Per-label centroids: the mean of the L2-normalized rows of the label, normalized to unit length
 * again like the enrolled speaker embeddings. Only rows with \p clustered_rows[i] != 0 count; a label without such a row
 * falls back to all of its rows. Returns (num_labels x num_cols) row-major, a label without
 * rows is all zero; \p present (optional) tells which labels have a centroid.
 * \p features is not modified.
 */
std::vector<float> ComputeLabelCentroids(
    const float* features, int32_t num_rows, int32_t num_cols,
    const std::vector<int32_t>& labels, const std::vector<uint8_t>& clustered_rows,
    int32_t num_labels, std::vector<uint8_t>* present = nullptr);

}  // namespace sherpaonnx::diarization

#endif  // SHERPA_ONNX_DIARIZATION_CLEAN_SPEECH_CLUSTERING_H
