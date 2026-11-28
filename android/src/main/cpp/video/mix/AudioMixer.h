#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "encode/ExportAudio.h"
#include "encode/ExportPlan.h"
#include "mix/MixEngine.h"
#include "mix/MixPlan.h"
#include "mix/MixRender.h"
#include "mix/MixSource.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

class MixPlayer;

/** Acquires the sources of `plan` from `store` and compiles it. */
Result<CompiledPtr> PrepareMix(const MixPlan& plan, SourceStore* store,
                               std::atomic<bool>* cancel);

/**
 * A mixer: its sources, the plan in use and the live engine. `Update` swaps
 * the plan while the mix plays (sources that stay are kept).
 */
class AudioMixer {
 public:
  static Result<std::shared_ptr<AudioMixer>> Create(const MixPlan& plan,
                                                    const std::string& spoolDir,
                                                    std::atomic<bool>* cancel);
  ~AudioMixer();

  const std::string& id() const { return id_; }
  /** The track sound of a composition cuts video ranges exactly (as the export does). */
  void SetExactVideoRanges(bool exact) { store_.SetExactVideoRanges(exact); }
  int sampleRate() const { return rate_; }
  int channels() const { return channels_; }

  /**
   * Replaces the plan. The sample rate and channel count of a mixer are
   * fixed (`AUDIO_MIX_INVALID_PLAN` when they change).
   */
  Status Update(const MixPlan& plan, std::atomic<bool>* cancel);
  /** The plan in use (offline renders read it, never the live playhead). */
  CompiledPtr plan() const;
  MixEngine& engine() { return *engine_; }
  /** The engine a player renders from; it outlives the mixer, so a render thread never owns the mixer. */
  std::shared_ptr<MixEngine> sharedEngine() const { return engine_; }
  void Memory(size_t* ramBytes, size_t* mappedBytes);

  /** The live output, if one plays this mixer. */
  std::shared_ptr<MixPlayer> player() const;
  void SetPlayer(std::shared_ptr<MixPlayer> p);

 private:
  AudioMixer(int rate, int channels, const std::string& spoolDir);

  std::string id_;
  const int rate_;
  const int channels_;
  SourceStore store_;
  std::shared_ptr<MixEngine> engine_;
  mutable std::mutex mu_;
  std::mutex updateMu_;
  CompiledPtr plan_;
  std::shared_ptr<MixPlayer> player_;
};

class MixRegistry {
 public:
  static MixRegistry& Instance();
  void Add(std::shared_ptr<AudioMixer> m);
  std::shared_ptr<AudioMixer> Get(const std::string& id);
  std::vector<std::shared_ptr<AudioMixer>> All();
  /** Stops its player and drops the mixer; false when unknown. */
  bool Release(const std::string& id);

 private:
  std::mutex mu_;
  std::unordered_map<std::string, std::shared_ptr<AudioMixer>> map_;
};

/** A compiled mix as the export's sound (frame 0 = output time 0). */
class MixPcmSource : public ExportPcmSource {
 public:
  explicit MixPcmSource(CompiledPtr mix) : mix_(std::move(mix)) {}
  int sampleRate() const override { return mix_->sampleRate; }
  int channels() const override { return mix_->channels; }
  int64_t frameCount() const override { return mix_->frames; }
  int64_t Read(int64_t offset, float* dst, int64_t count) override;
  const CompiledMix& mix() const { return *mix_; }

 private:
  CompiledPtr mix_;
};

/** E24: the sound of one video source of a composition. */
struct CompositionAudioSource {
  /** Its video buffer id ("" for an image). */
  std::string id;
  /** False: no decodable audio track (its pieces and layers are silent). */
  bool hasAudio = false;
  /** End of its audio track (us); the clips are cut there. */
  int64_t audioEndUs = -1;
};

/** E24: a layer's sound: `[sourceInUs, sourceInUs + toUs - fromUs)` at `fromUs`, times `volume`. */
struct CompositionLayerSound {
  int source = 1;
  int64_t fromUs = 0;
  int64_t toUs = 0;
  int64_t sourceInUs = 0;
  double volume = 1.0;
};

/**
 * The sound of a composition (E24): one clip per piece of `plan` from its
 * source's track (`sources[piece.source]`) at the piece's output start, and
 * one clip per layer with its volume. Blanks, stills, images and sources
 * without a track are silence. The export's track sound and the preview's are
 * this plan.
 */
MixPlan CompositionMixPlan(const ExportPlan& plan, const std::vector<CompositionAudioSource>& sources,
                           const std::vector<CompositionLayerSound>& layers, int rate,
                           int channels);

/**
 * The clip's own audio track cut like an export `plan`: one clip per source
 * piece at the piece's output start; blanks are silence.
 */
MixPlan TrackMixPlan(const ExportPlan& plan, const std::string& videoId, int rate,
                     int channels);

/**
 * `exportVideo`'s `audio: { buffer }`: a one-clip plan over the buffer at
 * its own rate and channel count.
 */
Result<std::shared_ptr<ExportPcmSource>> BufferMixSource(const std::string& bufferId);

/**
 * Renders frames `[fromFrame, toFrame)` of `mix` into a new offline AudioBuffer
 * (interleaved for two channels); returns its id.
 */
Result<std::string> RenderMixToBuffer(const CompiledMix& mix, int64_t fromFrame,
                                      int64_t toFrame, const std::string& spoolDir,
                                      std::atomic<bool>* cancel);

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
