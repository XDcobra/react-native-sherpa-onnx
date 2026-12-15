#ifndef SHERPA_ONNX_DIARIZATION_SESSION_H
#define SHERPA_ONNX_DIARIZATION_SESSION_H

#include "../ort/ProviderAttemptInfo.h"
#include "agglomerative-clustering.h"
#include "diarization-types.h"
#include "pyannote-segmentation-model.h"
#include "speaker-embedding-runner.h"
#include "speaker-timeline.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace sherpaonnx::diarization {

struct DiarizationInitConfig {
  std::string segmentation_model;
  std::string embedding_model;
  float window_shift_ratio = 0.1f;
  /**
   * Minimum clean-speech share of the segmentation window an embedding needs to take part in the
   * clustering; the others are assigned to the nearest centroid. In [0, 1], 0 disables the filter
   * (upstream default 0.2).
   */
  float min_active_ratio = 0.2f;
  int32_t num_clusters = -1;
  float threshold = 0.5f;
  /** Default false — upstream FastClusteringConfig.compute_confidence parity. */
  bool compute_confidence = false;
  float min_duration_on = 0.3f;
  float min_duration_off = 0.5f;
  int32_t num_threads = 1;
  std::string provider = "cpu";
  bool debug = false;
};

struct DiarizationProgress {
  /** 0..1 overall */
  float fraction = 0.f;
  /** "segmentation" | "embedding" | "clustering" */
  std::string phase;
  int32_t current = 0;
  int32_t total = 0;
};

using ProgressFn = std::function<void(const DiarizationProgress&)>;

struct ProcessOptions {
  bool include_overlap = false;
  ProgressFn on_progress;
  /**
   * The cancel hook of this run (a per-run flag of the module's run tracker, never cleared by the
   * session): polled between windows and embeddings; a true ends the run with kErrCancelled.
   */
  std::function<bool()> is_cancelled;
};

struct ProcessResult {
  Status status;
  std::vector<DiarizationSegment> segments;
  int32_t num_speakers = 0;
  /** Optional: speakers active per frame (only if include_overlap). */
  std::vector<int32_t> speakers_per_frame;
  int32_t sample_rate = 0;
};

struct ClusterEmbedding {
  int32_t speaker = 0;
  std::vector<float> embedding;
};

/**
 * Orchestrates segmentation → embeddings → clustering with cancel + recluster.
 */
class DiarizationSession {
 public:
  DiarizationSession();
  ~DiarizationSession();

  Status Initialize(const DiarizationInitConfig& config);
  void Release();
  bool isInitialized() const;
  /** The execution provider that runs (the accelerated one when either model runs on it). */
  const std::string& executionProvider() const { return execution_provider_; }
  /**
   * The attempts of the last Initialize, of both models in the order they ran, each
   * with its `model` (`segmentation`, `embedding`); "" when no attempt list ran.
   */
  const auto& providerAttempts() const { return provider_attempts_; }
  const std::string& providerReport() const { return provider_report_; }

  int32_t sampleRate() const;

  void setClustering(int32_t num_clusters, float threshold,
                     bool compute_confidence);
  ProcessResult Process(const float* mono_samples, int32_t num_samples,
                        int32_t sample_rate, const ProcessOptions& options);

  ProcessResult Process(const std::vector<float>& mono_samples,
                        int32_t sample_rate, const ProcessOptions& options);

  /** Re-run clustering on cached embeddings (no re-inference). */
  ProcessResult Recluster(int32_t num_clusters, float threshold,
                          bool compute_confidence);

  std::vector<ClusterEmbedding> getClusterEmbeddings() const;

 private:
  ProcessResult FinishFromCache(const ProcessOptions& options);
  std::vector<float> ResampleIfNeeded(const std::vector<float>& input,
                                      int32_t src_rate, int32_t dst_rate) const;

  PyannoteSegmentationModel segmentation_;
  ::sherpaonnx::speaker_embedding::SpeakerEmbeddingRunner embedding_;
  AgglomerativeClusterer clusterer_{ClusteringConfig{}};
  TimelineConfig timeline_config_{};

  bool initialized_ = false;

  // Cache for recluster
  std::vector<Int8Matrix> chunk_labels_;
  std::vector<int32_t> speakers_per_frame_;
  std::vector<ChunkSpeakerKey> chunk_speaker_keys_;
  /** Sample ranges per cached embedding row (aligned with embedding_matrix_). */
  std::vector<std::vector<SampleRange>> embedding_sample_ranges_;
  FloatMatrix embedding_matrix_;
  std::vector<int32_t> last_cluster_labels_;
  /** Rows of embedding_matrix_ the last clustering ran on (the others were only assigned). */
  std::vector<uint8_t> last_clustered_rows_;
  float min_active_ratio_ = 0.2f;
  std::vector<DiarizationSegment> last_segments_;
  std::unordered_map<int32_t, int32_t> last_speaker_map_;
  int32_t last_num_samples_ = 0;
  int32_t working_sample_rate_ = 0;
  std::string execution_provider_ = "cpu";
  std::string provider_report_;
  std::vector<sherpa_onnx::ProviderAttemptInfo> provider_attempts_;
};

}  // namespace sherpaonnx::diarization

#endif  // SHERPA_ONNX_DIARIZATION_SESSION_H
