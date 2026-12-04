package com.sherpaonnx.audio.pipeline

/**
 * Decides what the mic capture does when audio stops arriving or the recorder fails.
 * One rebuild is tried; if no audio came in since that rebuild, the capture is given up.
 * "Recording" must never mean "silently recording nothing".
 */
class MicRecoveryPolicy(
  private val stallMs: Long = 1000L,
  private val maxRebuildsWithoutData: Int = 1,
) {
  enum class Action { NONE, REBUILD, FAIL }

  private var rebuildsWithoutData = 0

  /** Audio arrived: the recorder works, earlier rebuild attempts are forgotten. */
  @Synchronized
  fun onData() {
    rebuildsWithoutData = 0
  }

  /** Periodic check. [lastDataMs] is the last audio (or the last rebuild when none came after it). */
  @Synchronized
  fun checkStall(nowMs: Long, lastDataMs: Long, paused: Boolean): Action {
    if (paused) return Action.NONE
    if (nowMs - lastDataMs < stallMs) return Action.NONE
    return nextAction()
  }

  /** The recorder reported an error or stopped by itself. */
  @Synchronized
  fun onRecorderFailure(): Action = nextAction()

  private fun nextAction(): Action {
    if (rebuildsWithoutData >= maxRebuildsWithoutData) return Action.FAIL
    rebuildsWithoutData++
    return Action.REBUILD
  }
}
