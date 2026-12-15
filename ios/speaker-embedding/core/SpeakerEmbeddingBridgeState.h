#pragma once

#ifdef __cplusplus

#include <string>

class SoInstancePipelines;

namespace sherpaonnx {
namespace speaker_embedding {
namespace bridge {

/**
 * The speaker identification live pipeline of each extractor instance (the busy policy of its
 * start; the quiesce step of a re-init or destroy of the extractor stops it through the same
 * tracker). The engines themselves live in the one shared registry of both platforms
 * (speaker-embedding-registry.h), not here.
 */
SoInstancePipelines &SpeakerIdentificationPipelines();

/** Remembers that the live pipeline of `instanceId` labels with `managerId`. */
void SpeakerIdentificationTrackManager(const std::string &instanceId, const std::string &managerId);

/** Stops the live pipelines that label with `managerId` (the quiesce step of a manager destroy). */
void SpeakerIdentificationStopForManager(const std::string &managerId);

/** Forgets the manager of `instanceId` (its extractor was destroyed). */
void SpeakerIdentificationForgetInstance(const std::string &instanceId);

}  // namespace bridge
}  // namespace speaker_embedding
}  // namespace sherpaonnx

#endif
