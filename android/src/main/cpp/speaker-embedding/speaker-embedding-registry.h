/**
 * speaker-embedding-registry.h
 *
 * The one instance registry of the speaker embedding extractors and managers, for both platforms
 * (Android JNI, iOS bridges): instance id -> engine with leases (common/init/SoEngineRegistry.h).
 * Every use of an extractor or a manager - a compute, an identify / verify / enroll, a manager
 * operation, a live speaker identification run - holds a lease while it touches the engine. The
 * speaker identification live start checks both registries (a usable extractor and a usable
 * manager) and the pipeline leases them, so a destroy of either ends it as stopped.
 *
 * This is the registry of the engine instances. It is not the process-wide extractor cache of
 * speaker-embedding-runner.h (RegistryKey: model x provider x threads), which shares one loaded
 * model between instances (speaker embedding, diarization) and stays as it is.
 *
 * Header-only; the registries are function-local statics (one definition across translation units).
 */

#ifndef SHERPA_ONNX_SPEAKER_EMBEDDING_REGISTRY_H
#define SHERPA_ONNX_SPEAKER_EMBEDDING_REGISTRY_H

#include "SoRunTracker.h"
#include "init/SoEngineRegistry.h"
#include "sherpa-onnx-speaker-embedding-wrapper.h"

namespace sherpaonnx {

using SpeakerEmbeddingExtractorLease = SoEngineLease<SpeakerEmbeddingExtractorWrapper>;
using SpeakerEmbeddingManagerLease = SoEngineLease<SpeakerEmbeddingManagerWrapper>;

/** Extractor instance id -> engine. */
inline SoEngineRegistry<SpeakerEmbeddingExtractorWrapper>& SpeakerEmbeddingExtractors() {
  static SoEngineRegistry<SpeakerEmbeddingExtractorWrapper> registry;
  return registry;
}

/**
 * The cancellable computes of each extractor (template v2.5: a compute that has an operationId
 * registers here before it leases the extractor; a destroy / re-init quiesce stops it and it
 * rejects SPEAKER_EMBEDDING_CANCELLED). A compute without an operationId has no cancel hook and
 * finishes on its lease. A manager has no cancellable run.
 */
inline so_run::Tracker& SpeakerEmbeddingRuns() {
  static auto* tracker = new so_run::Tracker;
  return *tracker;
}

/** Manager id -> engine. */
inline SoEngineRegistry<SpeakerEmbeddingManagerWrapper>& SpeakerEmbeddingManagers() {
  static SoEngineRegistry<SpeakerEmbeddingManagerWrapper> registry;
  return registry;
}

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_SPEAKER_EMBEDDING_REGISTRY_H
