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
 * them can take a whole cluster. Only the rows whose chunk has at least 20% of the segmentation
 * window as clean speech are clustered; every other row is assigned to the cluster whose centroid
 * is closest (cosine). When every row passes, or no more than max(2, num_clusters) rows pass,
 * all rows are clustered together.
 *
 * \p features row-major (num_rows x num_cols), modified in place (row normalize).
 * \p sample_ranges clean-speech sample ranges of every row (aligned with the rows).
 * \p num_samples length of the audio the ranges refer to; ranges are clamped to it.
 * \p window_size segmentation window length in samples.
 * \p silhouettes optional, as in AgglomerativeClusterer::Cluster. Rows that were assigned to a
 * centroid get the silhouette against the mean cosine distance to the members of each cluster.
 * Returns one label per row.
 */
std::vector<int32_t> ClusterWithCleanSpeechFilter(
    const AgglomerativeClusterer& clusterer, float* features, int32_t num_rows,
    int32_t num_cols,
    const std::vector<std::vector<SampleRange>>& sample_ranges,
    int32_t num_samples, int32_t window_size,
    std::vector<float>* silhouettes = nullptr);

}  // namespace sherpaonnx::diarization

#endif  // SHERPA_ONNX_DIARIZATION_CLEAN_SPEECH_CLUSTERING_H
