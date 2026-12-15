/**
 * alignment-engine.h
 *
 * One alignment engine of the engine registry (common/init/SoEngineRegistry.h): the per-engine
 * ONNX Runtime session (nullable: an engine without a model serves proportional, estimated and
 * vad) and what the load reported. The engine owns its session: it is created with the engine and
 * freed with it (the registry releases the engine when its last lease ends); there is no
 * process-wide session cache. Every use holds a lease on the engine for as long as it touches the
 * session. Both platforms use this one type.
 */

#ifndef SHERPA_ONNX_ALIGNMENT_ENGINE_H
#define SHERPA_ONNX_ALIGNMENT_ENGINE_H

#include "alignment-engine-config.h"
#include "sherpa_onnx_ctc_alignment.hpp"

#include <memory>
#include <string>

namespace sherpaonnx {

struct AlignmentEngine {
  /** Null for an engine without a model. */
  std::shared_ptr<sherpa_onnx::ctc_alignment::CtcAlignmentSession> session;
  /** The provider that runs; empty without a model. */
  std::string execution_provider;
  /** The attempt report of the session's creation; empty without a model. */
  std::string provider_report;

  AlignmentEngine() = default;
  AlignmentEngine(const AlignmentEngine&) = delete;
  AlignmentEngine& operator=(const AlignmentEngine&) = delete;

  /**
   * Loads the resolved config (ResolveAlignmentInit, or a caller that builds it itself): releases
   * the old session, checks the invariants and creates the session under the provider attempt list.
   * Never throws: the result says what happened (success, out of memory, provider failure, the
   * attempt report). A config without a model succeeds with no session.
   */
  AlignmentInitializeResult Initialize(const AlignmentEngineConfig& config);

  bool hasModel() const { return session != nullptr; }

  /**
   * The session of an accurate / forced-CTC run.
   * @throws SoCodedError `ALIGNMENT_MODEL_MISSING` when the engine has no model.
   */
  sherpa_onnx::ctc_alignment::CtcAlignmentSession& RequireSession() const;

  /** Drops the session (the model is freed when no run still holds it). */
  void release();
};

}  // namespace sherpaonnx

#endif  // SHERPA_ONNX_ALIGNMENT_ENGINE_H
