/**
 * SoOutputState.h
 *
 * A refused write into a live output of a pipeline (LiveOutputState.h): the output went away
 * (the pipeline fails with the module's code, the buffer in userInfo), or it was finalized (the
 * pipeline ends normally: status outputFinalized, completion reason `outputFinalized`). Every
 * worker decides it through so_output_refusal over its SoLiveOutputs, the same rule as Android
 * (`livePipeline/LiveOutputs.kt`).
 */

#pragma once

#include "LiveOutputState.h"
#include "../pipeline/core/SherpaOnnx+StreamingPipeline.h"

#include <stdexcept>
#include <string>

/**
 * A failed append or commit into a live output buffer. Only this failure can end a pipeline
 * normally (a finalized output) or with the output's gone code; any other exception (out of
 * memory, an engine failure) keeps its own reason.
 */
struct SoOutputWriteError : public std::runtime_error {
  using std::runtime_error::runtime_error;
};

inline bool so_is_output_write_error(const std::exception &e) {
  return dynamic_cast<const SoOutputWriteError *>(&e) != nullptr;
}

/** What a caught worker exception means for the pipeline's outputs. */
enum class SoOutputRefusal {
  /** Not a refused output write, or one into an output that still records: a failure of its own. */
  None,
  /** An output is finalized: the pipeline ends normally. */
  Finalized,
  /** An output went away: the pipeline fails with the error (`*gone`). */
  Gone,
};

/**
 * The outcome of `e` for `outputs`: only a refused write (SoOutputWriteError) looks at them; a
 * gone output wins over a finalized one.
 */
inline SoOutputRefusal so_output_refusal(const std::exception &e, const SoLiveOutputs &outputs,
                                         SoError *gone) {
  if (!so_is_output_write_error(e)) return SoOutputRefusal::None;
  bool finalized = false;
  SoError err = outputs.look(&finalized);
  if (err) {
    if (gone != nullptr) *gone = std::move(err);
    return SoOutputRefusal::Gone;
  }
  return finalized ? SoOutputRefusal::Finalized : SoOutputRefusal::None;
}

/** Stores a gone output as a worker's failure: its message, code and the buffer it names. */
inline void so_set_output_gone_failure(const SoError &gone, std::string *error, std::string *code,
                                       StreamingPipelineErrorBuffer *buffer) {
  if (error != nullptr) *error = gone.message;
  if (code != nullptr) *code = gone.code != nullptr ? gone.code : "";
  if (buffer != nullptr) {
    buffer->bufferId = gone.bufferId;
    buffer->bufferRole = gone.bufferRole != nullptr ? gone.bufferRole : "";
    buffer->bufferKind = gone.bufferKind != nullptr ? gone.bufferKind : "";
  }
}
