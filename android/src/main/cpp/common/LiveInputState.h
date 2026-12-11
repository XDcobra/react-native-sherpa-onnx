#pragma once

/**
 * The input of a running pipeline (both platforms). A worker that finds no new input looks at its
 * input once (pa_live_entry_input_at_end for a cursor, pa_live_entry_input_state,
 * txt_live_input_state / txt_live_entry_input_state, seg_live_input_state otherwise):
 *
 * -  1 finished: read to its end (or, without a cursor, finished): the pipeline ends normally.
 * -  0 still recording: the worker waits for more.
 * - -1 gone: the input id was released (a live audio buffer also: moved into an offline buffer)
 *   while it was still recording: the pipeline fails with so_input_gone_code, never waits.
 *
 * A worker holds its live audio entry (iOS: the shared_ptr, Android: the pin of its start), so a
 * finished recording is read to its end even when the id is released or moved meanwhile (a move
 * needs a finished buffer, and is refused while a cursor is open). A text or segment buffer's
 * release clears its cursors, so that input is gone once its id is, finished or not.
 *
 * Android mirrors the codes and messages in `livePipeline/LiveInputGone.kt`;
 * `src/__tests__/liveInputGone.test.ts` keeps both in step.
 */

#include "SoError.h"
#include "../audiobuffer/AudioRegistry.h"
#include "../segmentbuffer/SegmentRegistry.h"
#include "../textbuffer/TextRegistry.h"

#include <memory>
#include <string>

/** The kind of a pipeline's live input. */
enum class SoInputKind : unsigned char { Audio, Text, Segment };

/** The code a pipeline fails with when its live input of `kind` is gone. */
inline const char *so_input_gone_code(SoInputKind kind) {
  switch (kind) {
    case SoInputKind::Text:
      return "TEXT_BUFFER_NOT_FOUND";
    case SoInputKind::Segment:
      return "SEGMENT_BUFFER_NOT_FOUND";
    case SoInputKind::Audio:
    default:
      // Released or moved: the one code of a live audio buffer that is no longer valid.
      return kSoBufferInvalidatedCode;
  }
}

/** "Input live <audio|text|segment> buffer <id> was released [or moved] while the pipeline ran". */
inline std::string so_input_gone_message(SoInputKind kind, const std::string &id) {
  std::string m = "Input live ";
  m += kind == SoInputKind::Text ? "text" : kind == SoInputKind::Segment ? "segment" : "audio";
  m += " buffer ";
  m += id;
  m += kind == SoInputKind::Audio ? " was released or moved while the pipeline ran"
                                  : " was released while the pipeline ran";
  return m;
}

/** The thrown form: a coded failure (its catch keeps the code) that ends the pipeline. */
class SoInputGoneError : public SoCodedError {
 public:
  using SoCodedError::SoCodedError;
};

inline SoInputGoneError so_input_gone_error(SoInputKind kind, const std::string &id) {
  return SoInputGoneError(so_input_gone_code(kind), so_input_gone_message(kind, id));
}

/**
 * A cursor worker's look at its held live audio input after a drain that gave nothing: true
 * when the recording is finished and read to its end (end the pipeline normally), false while
 * more may come (wait). Throws so_input_gone_error when the input was released (or moved) while
 * it was still recording.
 */
inline bool so_live_audio_cursor_done(const std::shared_ptr<PaLiveEntry> &entry, int cursorId) {
  if (!entry) throw so_input_gone_error(SoInputKind::Audio, std::string());
  // bufferId never changes: no copy on this idle path.
  const int s = pa_live_entry_input_at_end(entry, entry->bufferId, cursorId);
  if (s < 0) throw so_input_gone_error(SoInputKind::Audio, entry->bufferId);
  return s == 1;
}

/**
 * A worker's look at its held live text input after it found nothing to read: true when
 * finished, false while it records; throws so_input_gone_error when the id was released.
 */
inline bool so_live_text_input_done(const std::shared_ptr<TxtLiveEntry> &entry) {
  if (!entry) throw so_input_gone_error(SoInputKind::Text, std::string());
  const int s = txt_live_entry_input_state(entry, entry->bufferId);
  if (s < 0) throw so_input_gone_error(SoInputKind::Text, entry->bufferId);
  return s == 1;
}
