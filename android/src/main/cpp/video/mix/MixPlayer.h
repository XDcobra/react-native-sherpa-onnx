#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "mix/MixEngine.h"
#include "preview/PlaybackClock.h"
#include "preview/Renderers.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

class AudioMixer;

struct MixPlayerStats {
  /** "paused", "playing" or "ended". */
  std::string state = "paused";
  int64_t positionUs = 0;
  int64_t durationUs = 0;
  /** Times the output ran dry while playing (the mix was late). */
  int64_t underruns = 0;
  /** Underruns the platform output reported itself (-1: not reported). */
  int64_t outputUnderruns = -1;
  /** Audio queued ahead of the playhead (ms). */
  double aheadMs = 0;
  /** Rendering time of one 10 ms block (ms): mean and max. */
  double renderMsMean = 0;
  double renderMsMax = 0;
  int64_t blocks = 0;
  uint64_t planSwaps = 0;
};

/**
 * Plays a mixer through a platform audio output. A thread renders 10 ms
 * blocks from the mixer's engine ahead of the playhead and writes them to
 * the output; all output calls happen on that thread. With a clock (iOS
 * synchronizer) the position is the clock's media time, otherwise the
 * output's head position.
 */
class MixPlayer {
 public:
  MixPlayer(std::shared_ptr<AudioMixer> mixer,
            std::unique_ptr<preview::IAudioRenderer> output,
            std::unique_ptr<preview::IPlaybackClock> clock);
  ~MixPlayer();

  /** Opens the output and starts the render thread (paused). */
  Status Open();
  void Play();
  void Pause();
  void Seek(int64_t us);
  void SetVolume(float v);
  /**
   * The app went to the background where it is suspended (iOS without the
   * `audio` background mode): a playing mix holds, and plays on at
   * AppForeground.
   */
  void AppBackground();
  /**
   * The app is in the foreground again: a mix the background held, or a
   * playing one whose clock stands still, is fed again from its position (the
   * output flushed first), and a held one plays on.
   */
  void AppForeground();
  /** Stops the thread and closes the output. */
  void Stop();
  MixPlayerStats Stats();

 private:
  enum class Cmd { None, Play, Pause, Seek };
  void Loop();
  void ApplyCommands();
  int64_t PositionFrames();
  void Fill();
  /** Render thread: drop what the output holds and continue from `frame`. */
  void RestartAt(int64_t frame);

  /**
   * What the render thread uses of the mixer: its engine (shared, so the
   * thread never holds the mixer itself: the last reference of a mixer that
   * dropped on the render thread would make the mixer's destructor join it)
   * and its id for the log.
   */
  std::shared_ptr<MixEngine> engine_;
  std::string mixerId_;
  std::unique_ptr<preview::IAudioRenderer> out_;
  std::unique_ptr<preview::IPlaybackClock> clock_;
  int rate_ = 48000;
  int channels_ = 2;
  int block_ = 480;

  std::mutex cmdMu_;
  std::condition_variable cv_;
  bool wantPlay_ = false;
  /** A `Play` since the last command was applied (play after the end starts over). */
  bool playRequested_ = false;
  /** The background held a playing mix (AppBackground): it plays on at AppForeground. */
  bool resumeOnForeground_ = false;
  /** Feed the output again from the position (it may have lost what it held). */
  bool refeed_ = false;
  int64_t wantSeekFrame_ = -1;
  float wantVolume_ = -1;
  bool cmdPending_ = false;

  std::atomic<bool> run_{false};
  std::thread thread_;

  // Render-thread state.
  bool playing_ = false;
  bool ended_ = false;
  bool started_ = false;
  bool starved_ = false;
  int64_t baseFrame_ = 0;
  int64_t written_ = 0;
  std::vector<float> pending_;
  int pendingFrames_ = 0;
  int pendingOffset_ = 0;
  int64_t pendingFrame_ = 0;
  /** A seek the engine has not applied yet (-1: none). */
  int64_t seekPending_ = -1;
  /** Frame where the mix ends once it is all written (-1 before that). */
  int64_t endFrame_ = -1;

  std::mutex statsMu_;
  MixPlayerStats stats_;
  double renderMsSum_ = 0;
  double lastLogMs_ = 0;
};

}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
