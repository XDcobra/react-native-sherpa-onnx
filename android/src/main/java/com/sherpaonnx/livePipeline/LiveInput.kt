package com.sherpaonnx.livePipeline

import com.sherpaonnx.audio.pipeline.AudioBufferNative
import com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes
import com.sherpaonnx.segment.pipeline.SegmentErrorCodes
import com.sherpaonnx.text.pipeline.LiveTextEntry
import com.sherpaonnx.text.pipeline.TextErrorCodes
import java.util.concurrent.atomic.AtomicBoolean

/**
 * What a streaming worker reads its live audio input through: the pin its start made (the entry
 * stays readable after its id is released or moved, like the entry an iOS worker holds) and, for
 * a cursor worker, the cursor. The worker's own thread closes it when it ends; until it ran,
 * the start's lease owns pin and cursor.
 *
 * The liveness looks are the shared C++ ones (`cpp/common/LiveInputState.h`): a worker that
 * finds nothing to read ends normally on 1, waits on 0 and fails with [LiveInputGone] on -1.
 */
internal interface LiveAudioInput {
  val bufferId: String

  /**
   * Drains up to [maxSamples] into [out] at [offset]; the number of samples written.
   * @throws com.sherpaonnx.audio.pipeline.PipelineAudioException `AUDIO_CURSOR_LAG_EXCEEDED`
   *   when the cursor fell behind the retained data.
   */
  fun drainInto(out: FloatArray, offset: Int, maxSamples: Int): Int

  /**
   * 1: finished and read to its end, 0: more may come (a finished recording is read to its end
   * after its id goes), -1: released (or moved) while it was still recording.
   */
  fun cursorAtEnd(): Int

  /** Without a cursor: 1 finished (final), 0 recording, -1 released before it finished. */
  fun inputState(): Int

  /** The ring slice [LiveEntry.getSamplesSlice] reads, from the held entry. */
  fun samplesSlice(startFrame: Int, frameCount: Int): FloatArray

  /** Releases the cursor and the pin; later calls do nothing. Only the worker's thread calls it. */
  fun close()
}

/** [LiveAudioInput] over the pin (and cursor, -1 = none) of a start ([LiveStartLease]). */
internal class PinnedLiveAudioInput(
  override val bufferId: String,
  private val pin: Long,
  private val cursorId: Int = -1,
) : LiveAudioInput {
  private val closed = AtomicBoolean(false)

  override fun drainInto(out: FloatArray, offset: Int, maxSamples: Int): Int {
    if (maxSamples <= 0 || offset < 0 || offset >= out.size) return 0
    return AudioBufferNative.nativePinnedDrainCursorInto(pin, cursorId, out, offset, maxSamples)
  }

  override fun cursorAtEnd(): Int = AudioBufferNative.nativePinnedInputAtEnd(pin, bufferId, cursorId)

  override fun inputState(): Int = AudioBufferNative.nativePinnedLiveInputState(pin, bufferId)

  override fun samplesSlice(startFrame: Int, frameCount: Int): FloatArray =
    AudioBufferNative.nativePinnedReadLiveSlice(pin, startFrame, frameCount) ?: FloatArray(0)

  override fun close() {
    if (!closed.compareAndSet(false, true)) return
    if (cursorId >= 0) {
      try {
        AudioBufferNative.nativePinnedReleaseCursor(pin, cursorId)
      } catch (_: Throwable) {
      }
    }
    if (pin != 0L) {
      try {
        AudioBufferNative.nativeUnpinLive(pin)
      } catch (_: Throwable) {
      }
    }
  }
}

/**
 * The failure of a pipeline whose live input went away while it ran (released, or a live audio
 * buffer moved into an offline buffer) while it was still recording. Mirrors
 * `cpp/common/LiveInputState.h` (`so_input_gone_code`, `so_input_gone_message`);
 * `src/__tests__/liveInputGone.test.ts` keeps both in step.
 */
internal object LiveInputGone {
  const val AUDIO_CODE: String = PipelineAudioErrorCodes.BUFFER_INVALIDATED
  const val TEXT_CODE: String = TextErrorCodes.BUFFER_NOT_FOUND
  const val SEGMENT_CODE: String = SegmentErrorCodes.BUFFER_NOT_FOUND

  fun audio(bufferId: String): PipelineFailureException =
    PipelineFailureException(
      AUDIO_CODE,
      "Input live audio buffer $bufferId was released or moved while the pipeline ran",
      fatal = true,
    )

  fun text(bufferId: String): PipelineFailureException =
    PipelineFailureException(
      TEXT_CODE,
      "Input live text buffer $bufferId was released while the pipeline ran",
      fatal = true,
    )

  fun segment(bufferId: String): PipelineFailureException =
    PipelineFailureException(
      SEGMENT_CODE,
      "Input live segment buffer $bufferId was released while the pipeline ran",
      fatal = true,
    )
}

/**
 * A cursor worker's look at its input after a drain that gave nothing: true when the recording is
 * finished and read to its end (end the pipeline normally), false while more may come (wait).
 * @throws PipelineFailureException [LiveInputGone.audio] when the input was released or moved
 *   while it was still recording.
 */
internal fun LiveAudioInput.cursorDone(): Boolean =
  when (cursorAtEnd()) {
    1 -> true
    0 -> false
    else -> throw LiveInputGone.audio(bufferId)
  }

/**
 * The live audio input of buffer [index] ([bufferId]) for a worker: its pin and its cursor (-1
 * when the spec opened none). The lease still owns both until [claimInput].
 */
internal fun LiveStartLease.liveAudioInput(index: Int, bufferId: String): LiveAudioInput =
  PinnedLiveAudioInput(bufferId, pin(index), cursor(index))

/** Hands the pin and the cursor of buffer [index] to the worker that started with them. */
internal fun LiveStartLease.claimInput(index: Int) {
  claimCursor(index)
  claimPin(index)
}

/**
 * A worker's look at its live text input when it found nothing to read: true when finished,
 * false while it records.
 * @throws PipelineFailureException [LiveInputGone.text] when the id was released (a release clears
 *   the cursors, finished or not).
 */
internal fun LiveTextEntry.inputDone(): Boolean =
  when (state) {
    LiveTextEntry.State.FINISHED -> true
    LiveTextEntry.State.RECORDING -> false
    LiveTextEntry.State.GONE -> throw LiveInputGone.text(bufferId)
  }
