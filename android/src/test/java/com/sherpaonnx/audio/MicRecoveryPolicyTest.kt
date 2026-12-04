package com.sherpaonnx.audio

import com.sherpaonnx.audio.pipeline.MicRecoveryPolicy
import com.sherpaonnx.audio.pipeline.MicRecoveryPolicy.Action
import org.junit.Assert.assertEquals
import org.junit.Test

class MicRecoveryPolicyTest {
  @Test
  fun noActionWhileAudioKeepsComing() {
    val policy = MicRecoveryPolicy(stallMs = 1000)
    assertEquals(Action.NONE, policy.checkStall(nowMs = 900, lastDataMs = 0, paused = false))
    assertEquals(Action.NONE, policy.checkStall(nowMs = 5000, lastDataMs = 4500, paused = false))
  }

  @Test
  fun stallRebuildsOnceThenFails() {
    val policy = MicRecoveryPolicy(stallMs = 1000)
    assertEquals(Action.REBUILD, policy.checkStall(nowMs = 1000, lastDataMs = 0, paused = false))
    assertEquals(Action.FAIL, policy.checkStall(nowMs = 2100, lastDataMs = 1000, paused = false))
  }

  @Test
  fun dataAfterARebuildForgetsTheAttempt() {
    val policy = MicRecoveryPolicy(stallMs = 1000)
    assertEquals(Action.REBUILD, policy.checkStall(nowMs = 1000, lastDataMs = 0, paused = false))
    policy.onData()
    assertEquals(Action.REBUILD, policy.checkStall(nowMs = 9000, lastDataMs = 7000, paused = false))
  }

  @Test
  fun pausedCaptureNeverStalls() {
    val policy = MicRecoveryPolicy(stallMs = 1000)
    assertEquals(Action.NONE, policy.checkStall(nowMs = 60_000, lastDataMs = 0, paused = true))
  }

  @Test
  fun recorderFailureRebuildsOnceThenFails() {
    val policy = MicRecoveryPolicy()
    assertEquals(Action.REBUILD, policy.onRecorderFailure())
    assertEquals(Action.FAIL, policy.onRecorderFailure())
  }

  @Test
  fun stallAndRecorderFailureShareTheBudget() {
    val policy = MicRecoveryPolicy(stallMs = 1000)
    assertEquals(Action.REBUILD, policy.onRecorderFailure())
    assertEquals(Action.FAIL, policy.checkStall(nowMs = 3000, lastDataMs = 1000, paused = false))
  }
}
