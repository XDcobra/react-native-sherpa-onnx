#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "preview/AudioFeeder.h"
#include "preview/PlaybackClock.h"
#include "preview/Renderers.h"

namespace sherpa_onnx {
namespace video {
namespace mix {

class AudioMixer;

/**
 * The platform bridges' side of the mixer (JNI and Objective-C++ share it).
 * Every call returns a small JSON object; a failure is
 * `{"errorCode": …, "message": …}`.
 */
namespace bridge {

/** `{"mixerId","sampleRate","channels","durationUs","crossfades":[…]}`. */
std::string Create(const std::vector<double>& numbers,
                   const std::vector<std::string>& strings,
                   const std::string& spoolDir);
std::string Update(const std::string& id, const std::vector<double>& numbers,
                   const std::vector<std::string>& strings);
/** `{"bufferId"}`: `[fromUs, toUs)` of the mix (`toUs < 0`: to the end). */
std::string RenderToBuffer(const std::string& id, int64_t fromUs, int64_t toUs,
                           const std::string& spoolDir);
/**
 * `{"levels":[[peakL, peakR, rmsL, rmsR], …]}` for `[fromUs, toUs)` pairs
 * (mono mixes repeat the one channel).
 */
std::string Measure(const std::string& id, const std::vector<int64_t>& ranges);
/** Playback, plan and memory readouts. */
std::string StatusJson(const std::string& id);
/** True when the mixer has a live output already. */
bool HasPlayer(const std::string& id);
/** Starts a live output for the mixer (paused). */
std::string OpenPlayer(const std::string& id,
                       std::unique_ptr<preview::IAudioRenderer> output,
                       std::unique_ptr<preview::IPlaybackClock> clock);
/** `play`, `pause`, `seek` (`arg` µs), `volume` (`arg` 0..1). */
std::string Command(const std::string& id, const std::string& command, double arg);
/**
 * Makes the mixer the sound of a video preview (its live output stops);
 * an empty `playerId` gives the preview its own track back.
 */
std::string AttachPreview(const std::string& id, const std::string& playerId);
std::string Release(const std::string& id);
/**
 * The app went to the background where it is suspended (iOS without the
 * `audio` background mode): the playing live outputs hold (MixPlayer::AppBackground).
 */
void NotifyAppBackground();
/** The app is in the foreground again: see MixPlayer::AppForeground. */
void NotifyAppForeground();

/**
 * The mixer as the sound of a preview: the preview's media time is mix time
 * (a composition preview: the output timeline, frame 0 = output time 0).
 */
std::shared_ptr<preview::IPcmProvider> MakePreviewProvider(std::shared_ptr<AudioMixer> mixer);
/** The mixer behind a provider made by `MakePreviewProvider` (null for another provider). */
std::shared_ptr<AudioMixer> MixerOfProvider(const std::shared_ptr<preview::IPcmProvider>& p);

std::string JsonEscape(const std::string& s);
std::string ErrorJson(const std::string& code, const std::string& message);

}  // namespace bridge
}  // namespace mix
}  // namespace video
}  // namespace sherpa_onnx
