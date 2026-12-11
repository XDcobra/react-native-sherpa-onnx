package com.sherpaonnx.pcm

import android.media.AudioTrack
import com.sherpaonnx.audio.pipeline.AudioBufferNative
import com.sherpaonnx.audio.pipeline.LiveEntry
import com.sherpaonnx.audio.pipeline.LiveFramesAppendedEvent
import com.sherpaonnx.audio.pipeline.OfflineEntry
import com.sherpaonnx.errors.OfflineOomError
import java.util.ArrayDeque
import java.util.concurrent.TimeUnit
import java.util.concurrent.atomic.AtomicBoolean
import java.util.concurrent.atomic.AtomicInteger
import java.util.concurrent.locks.ReentrantLock
import kotlin.concurrent.withLock
import kotlin.math.max

private const val DEFAULT_DRAIN_CHUNK_SIZE = 4096
private const val DEFAULT_MAX_BUFFERED_MS = 300
private const val DRAIN_WAIT_MS = 10L
private const val WRITE_WAIT_MS = 200L
/** Full-queue waits (of DRAIN_WAIT_MS) between two looks at whether a live source is still there. */
private const val SOURCE_CHECK_EVERY_WAITS = 50
private const val DEFAULT_POSITION_INTERVAL_MS = 50
// A paused track is settled once its head stood still for 40 ms (a mixer period is 20 ms).
private const val POSITION_SETTLE_POLL_MS = 5L
private const val POSITION_SETTLE_STABLE_NS = 40_000_000L
private const val POSITION_SETTLE_MAX_NS = 200_000_000L

private data class ChunkSlot(
  val data: FloatArray,
  var size: Int = 0,
)

private data class TerminalErrorState(
  val code: String,
  val message: String,
  val cause: Throwable? = null,
)

private data class DequeueResult(
  val slot: ChunkSlot? = null,
  val sourceExhausted: Boolean = false,
)

/**
 * What one live drain holds on the buffer: a native reference to the entry (it outlives the buffer
 * id, so a finished recording can still be read to its end after the app released the id), its
 * cursor and the append listener. The drain thread frees them when it ends (destroy and seek join
 * it first), so the native reference is never dropped under a running drain.
 */
private class LiveDrainHandles(
  val entry: LiveEntry,
  val pin: Long,
  val cursorId: Int,
  val listener: (LiveFramesAppendedEvent) -> Unit,
) {
  private val closed = AtomicBoolean(false)

  fun close() {
    if (!closed.compareAndSet(false, true)) return
    entry.removeAppendListener(listener)
    entry.releaseCursor(cursorId)
    AudioBufferNative.nativeUnpinLive(pin)
  }
}

/**
 * A pin and a cursor of the live buffer that the create's shared start check already opened (the
 * cursor placed at the start position). [PcmPlayerSession.startLiveDrain] owns them from the call
 * on, also when it does not drain.
 */
internal class AcquiredLiveCursor(val pin: Long, val cursorId: Int)

internal class PcmPlayerSession(
  val playerId: String,
  val bufferId: String,
  val sampleRate: Int,
  val channels: Int,
  val track: AudioTrack,
  /** Audio-session intent of this session (unique per session, so a reused player id cannot drop another player's intent). */
  val intentId: String,
  val offlineEntry: OfflineEntry? = null,
  val liveEntry: LiveEntry? = null
) {
  @Volatile var destroyed = false

  /** Callback invoked on a background thread when playback reaches end-of-stream. */
  var onEnded: (() -> Unit)? = null

  /** Callback invoked on a background thread when a terminal playback error occurs. */
  var onTerminalError: ((code: String, message: String) -> Unit)? = null

  /**
   * Native playhead push while PLAYING. Interval is wall-clock ms between emits.
   * Fired on the position-reporting thread (not the main thread).
   */
  var onPosition: ((positionUs: Double) -> Unit)? = null

  private val positionReporting = AtomicBoolean(false)
  @Volatile private var positionThread: Thread? = null
  private val positionIntervalMs = AtomicInteger(DEFAULT_POSITION_INTERVAL_MS)

  // ---- Generation counter for seek/restart cancellation ----
  private val drainGeneration = AtomicInteger(0)

  // ---- Playback position tracking ----
  @Volatile private var headPosAtCycleStart: Long = 0L
  @Volatile private var framesWrittenInCycle: Long = 0L
  @Volatile private var seekPositionSamples: Long = 0L
  /**
   * Absolute sample the playhead stood at once [pause] had settled; -1 while not held.
   * The track keeps moving its head for a few ms after `pause()` returns (the mixer
   * period), so a read before the track settled would differ from every later read.
   */
  @Volatile private var heldPositionSample: Long = -1L
  private val endedEmitted = AtomicBoolean(false)

  // Lock to serialize seek/restart operations
  private val seekLock = ReentrantLock()

  // ---- Bounded queue policy (time-based budget) ----
  private val maxBufferedFrames = max(
    (sampleRate * DEFAULT_MAX_BUFFERED_MS) / 1000,
    DEFAULT_DRAIN_CHUNK_SIZE * 2
  )
  private val resumeBufferedFrames = max(maxBufferedFrames / 2, DEFAULT_DRAIN_CHUNK_SIZE)
  private val poolSlotCount = max(
    2,
    ((maxBufferedFrames + DEFAULT_DRAIN_CHUNK_SIZE - 1) / DEFAULT_DRAIN_CHUNK_SIZE) + 2
  )

  private val queueLock = ReentrantLock()
  private val queueHasData = queueLock.newCondition()
  private val queueCanProduce = queueLock.newCondition()
  private val queuedSlots = ArrayDeque<ChunkSlot>()
  private val slotPool = ArrayDeque<ChunkSlot>()
  private var queuedFrames = 0
  private var highWaterActive = false
  private val writeThreadStop = AtomicBoolean(false)
  private val cleanupStarted = AtomicBoolean(false)
  private val sourceExhaustedGeneration = AtomicInteger(-1)

  @Volatile private var terminalError: TerminalErrorState? = null

  init {
    repeat(poolSlotCount) {
      slotPool.addLast(ChunkSlot(FloatArray(DEFAULT_DRAIN_CHUNK_SIZE)))
    }
  }

  private val writeThread = Thread({
    while (true) {
      val next = try {
        dequeueForWrite()
      } catch (_: InterruptedException) {
        break
      }

      if (next == null) break
      if (next.sourceExhausted) {
        handleSourceExhausted()
        continue
      }

      val slot = next.slot ?: continue
      if (!destroyed) {
        try {
          track.write(slot.data, 0, slot.size, AudioTrack.WRITE_BLOCKING)
          framesWrittenInCycle += slot.size
        } catch (_: IllegalStateException) {
          break
        } catch (e: OutOfMemoryError) {
          failOfflineOom("writeThread", e)
          break
        } finally {
          recycleSlot(slot)
        }
      } else {
        recycleSlot(slot)
      }
    }
  }, "pcm-write-$playerId").also {
    it.isDaemon = true
    it.start()
  }

  // Optional background drainer for live/offline pipeline buffer sources.
  private val drainLock = ReentrantLock()
  private val drainDataAvailable = drainLock.newCondition()
  @Volatile private var liveDrainThread: Thread? = null
  @Volatile private var offlineDrainThread: Thread? = null

  fun terminalErrorSnapshot(): Pair<String, String>? {
    val err = terminalError ?: return null
    return err.code to err.message
  }

  fun terminalErrorCause(): Throwable? = terminalError?.cause

  private fun framesToMs(frames: Int): Int {
    if (sampleRate <= 0) return 0
    return ((frames.toLong() * 1000L) / sampleRate.toLong()).toInt()
  }

  private fun queueSnapshot(): Pair<Int, Int> = queueLock.withLock {
    queuedFrames to queuedSlots.size
  }

  private fun clearBufferedQueueLocked() {
    while (queuedSlots.isNotEmpty()) {
      val slot = queuedSlots.removeFirst()
      slot.size = 0
      slotPool.addLast(slot)
    }
    queuedFrames = 0
    sourceExhaustedGeneration.set(-1)
    if (highWaterActive) {
      highWaterActive = false
    }
  }

  private fun markSourceExhausted(gen: Int) {
    sourceExhaustedGeneration.set(gen)
    queueLock.withLock {
      queueHasData.signalAll()
    }
  }

  @Throws(InterruptedException::class)
  private fun dequeueForWrite(): DequeueResult? {
    queueLock.withLock {
      while (true) {
        if (writeThreadStop.get()) return null

        if (queuedSlots.isNotEmpty()) {
          val slot = queuedSlots.removeFirst()
          queuedFrames = (queuedFrames - slot.size).coerceAtLeast(0)
          if (highWaterActive && queuedFrames <= resumeBufferedFrames) {
            highWaterActive = false
          }
          queueCanProduce.signalAll()
          return DequeueResult(slot = slot)
        }

        val gen = drainGeneration.get()
        if (!destroyed && sourceExhaustedGeneration.get() == gen) {
          sourceExhaustedGeneration.compareAndSet(gen, -1)
          return DequeueResult(sourceExhausted = true)
        }

        if (destroyed || terminalError != null) {
          return null
        }

        queueHasData.await(WRITE_WAIT_MS, TimeUnit.MILLISECONDS)
      }
    }
  }

  @Throws(InterruptedException::class)
  private fun acquireWritableSlot(gen: Int, checkSource: (() -> Unit)? = null): ChunkSlot? {
    var waitStartNs = 0L
    var fullWaits = 0
    queueLock.withLock {
      while (true) {
        if (destroyed || writeThreadStop.get() || terminalError != null || drainGeneration.get() != gen) {
          return null
        }

        if (queuedFrames >= maxBufferedFrames) {
          if (!highWaterActive) {
            highWaterActive = true
          }
          if (waitStartNs == 0L) {
            waitStartNs = System.nanoTime()
          }
          queueCanProduce.await(DRAIN_WAIT_MS, TimeUnit.MILLISECONDS)
          // A paused player keeps a full queue and never reads the source: look now and then
          // whether the source is still there, so a released buffer does not stay pinned.
          if (destroyed || writeThreadStop.get() || terminalError != null || drainGeneration.get() != gen) {
            return null
          }
          if (checkSource != null && ++fullWaits % SOURCE_CHECK_EVERY_WAITS == 0) {
            checkSource()
          }
          continue
        }

        val slot = if (slotPool.isNotEmpty()) slotPool.removeFirst() else null
        if (slot != null) {
          return slot
        }

        if (waitStartNs == 0L) {
          waitStartNs = System.nanoTime()
        }
        queueCanProduce.await(DRAIN_WAIT_MS, TimeUnit.MILLISECONDS)
      }
    }
  }

  private fun recycleSlot(slot: ChunkSlot) {
    queueLock.withLock {
      slot.size = 0
      slotPool.addLast(slot)
      queueCanProduce.signalAll()
    }
  }

  private fun enqueueFilledSlot(slot: ChunkSlot, size: Int, gen: Int): Boolean {
    if (size <= 0) {
      recycleSlot(slot)
      return false
    }

    queueLock.withLock {
      if (destroyed || writeThreadStop.get() || terminalError != null || drainGeneration.get() != gen) {
        slot.size = 0
        slotPool.addLast(slot)
        queueCanProduce.signalAll()
        return false
      }

      slot.size = size
      queuedSlots.addLast(slot)
      queuedFrames += size
      if (!highWaterActive && queuedFrames >= maxBufferedFrames) {
        highWaterActive = true
      }
      queueHasData.signal()
      return true
    }
  }

  @Throws(InterruptedException::class)
  private fun enqueueCopiedSamples(samples: FloatArray, gen: Int): Boolean {
    var offset = 0
    while (offset < samples.size) {
      val slot = acquireWritableSlot(gen) ?: return false
      val count = minOf(slot.data.size, samples.size - offset)
      System.arraycopy(samples, offset, slot.data, 0, count)
      if (!enqueueFilledSlot(slot, count, gen)) {
        return false
      }
      offset += count
    }
    return true
  }

  private fun failOfflineOom(path: String, error: OutOfMemoryError) {
    val first = terminalError == null
    if (first) {
      terminalError = TerminalErrorState(
        code = "PCM_PLAYER_OUT_OF_MEMORY",
        message = OfflineOomError.message("playback"),
        cause = error
      )
    }

    android.util.Log.e(
      "PcmPlayerSession",
      "PCM_PLAYER_OUT_OF_MEMORY $path bufferId=$bufferId queuedFrames=${queueSnapshot().first}; stopping playback",
      error
    )

    destroyed = true
    drainGeneration.incrementAndGet()
    drainLock.withLock { drainDataAvailable.signalAll() }
    queueLock.withLock {
      clearBufferedQueueLocked()
      writeThreadStop.set(true)
      queueHasData.signalAll()
      queueCanProduce.signalAll()
    }

    if (first) {
      val err = terminalError
      if (err != null) {
        onTerminalError?.invoke(err.code, err.message)
      }
    }
  }

  /**
   * A buffer read or cursor failed with a pipeline code (`AUDIO_BUFFER_SOURCE_MODIFIED`: the
   * file an offline buffer maps was changed; `AUDIO_BUFFER_INVALIDATED`: a live buffer was moved
   * or released). Playback ends with that code: the player keeps what is queued, stays
   * registered, and every later call rejects with the code until the app destroys the player
   * (the same on iOS).
   *
   * Runs on a drain thread (or the seek caller): [onTerminalError] must not call [destroy] on
   * that thread, which would wait its full 1 s join timeout for itself. The service frees the
   * player's resources from a thread of its own.
   */
  private fun failPipeline(e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
    val first = terminalError == null
    if (first) {
      terminalError = TerminalErrorState(code = e.code, message = e.message ?: e.code, cause = e)
    }
    queueLock.withLock {
      queueCanProduce.signalAll()
      queueHasData.signalAll()
    }
    drainLock.withLock { drainDataAvailable.signalAll() }
    if (first) {
      val err = terminalError
      if (err != null) onTerminalError?.invoke(err.code, err.message)
    }
  }

  /** Enqueue float PCM for native playback. */
  fun enqueueMonoFloat32(samples: FloatArray) {
    if (destroyed || samples.isEmpty()) return
    val gen = drainGeneration.get()
    try {
      enqueueCopiedSamples(samples, gen)
    } catch (e: OutOfMemoryError) {
      failOfflineOom("enqueueMonoFloat32", e)
    } catch (_: InterruptedException) {
      Thread.currentThread().interrupt()
    }
  }

  /** Stream an offline buffer to the player queue in the background. */
  fun startOfflineDrain(startSampleIndex: Long = 0, chunkSize: Int = DEFAULT_DRAIN_CHUNK_SIZE) {
    val entry = offlineEntry ?: return
    if (destroyed) return
    val gen = drainGeneration.get()
        offlineDrainThread = Thread({
      try {
        entry.createReader().use { reader ->
          if (startSampleIndex > 0) reader.seekToSample(startSampleIndex.toInt())
          var chunksRead = 0L
          val rt = Runtime.getRuntime()
          while (!destroyed && terminalError == null && drainGeneration.get() == gen) {
            val slot = acquireWritableSlot(gen) ?: break
            val read = reader.readSamples(slot.data, 0, slot.data.size)
            if (read <= 0) {
              recycleSlot(slot)
              break
            }
            if (!enqueueFilledSlot(slot, read, gen)) {
              break
            }
            chunksRead++
            if (chunksRead % 128L == 0L) {
              val snapshot = queueSnapshot()
              val free = rt.freeMemory()
              val total = rt.totalMemory()
              val max = rt.maxMemory()
                          }
          }
        }
      } catch (e: OutOfMemoryError) {
        failOfflineOom("offlineDrain", e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        failPipeline(e)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
      } catch (_: Exception) {
        // Best effort: playback is canceled if the session is destroyed.
      }
      // If not interrupted by seek/destroy, signal end-of-stream
      if (!destroyed && terminalError == null && drainGeneration.get() == gen) {
        markSourceExhausted(gen)
      }
    }, "pcm-offline-drain-$playerId").also {
      it.isDaemon = true
      it.start()
    }
  }

  /**
   * Drain a live buffer cursor and play chunks as soon as they are appended. A seek opens its own
   * pin and cursor at [startAbsolutePos]; the create hands over the ones its start check opened
   * ([acquired]).
   */
  fun startLiveDrain(
    startAbsolutePos: Long = -1,
    chunkSize: Int = DEFAULT_DRAIN_CHUNK_SIZE,
    acquired: AcquiredLiveCursor? = null,
  ) {
    val entry = liveEntry
    if (entry == null || destroyed) {
      // Nothing drains: give back what the create handed over.
      acquired?.let {
        runCatching { AudioBufferNative.nativeReleaseCursor(bufferId, it.cursorId) }
        runCatching { AudioBufferNative.nativeUnpinLive(it.pin) }
      }
      return
    }
    val gen = drainGeneration.get()

    val pin: Long
    val cursorId: Int
    if (acquired != null) {
      pin = acquired.pin
      cursorId = acquired.cursorId
    } else {
      pin = AudioBufferNative.nativePinLive(entry.bufferId)
      if (pin == 0L) throw liveBufferGone(entry)
      cursorId = try {
        entry.createCursorHandle().also { cursor ->
          if (startAbsolutePos >= 0) entry.seekCursor(cursor, startAbsolutePos)
        }
      } catch (e: Throwable) {
        AudioBufferNative.nativeUnpinLive(pin)
        throw e
      }
    }
    val listener: (LiveFramesAppendedEvent) -> Unit = {
      drainLock.withLock { drainDataAvailable.signal() }
    }
    val handles = LiveDrainHandles(entry, pin, cursorId, listener)
    try {
      entry.addAppendListener(listener)
    } catch (e: Throwable) {
      handles.close()
      throw e
    }

    liveDrainThread = Thread({
      try {
        while (!destroyed && terminalError == null && drainGeneration.get() == gen) {
          // Throws AUDIO_BUFFER_INVALIDATED when the buffer was released or moved while it still
          // recorded and the queue is full.
          val slot = acquireWritableSlot(gen, checkSource = {
            if (AudioBufferNative.nativePinnedInputAtEnd(pin, cursorId) < 0) {
              throw liveBufferGone(entry)
            }
          }) ?: break
          val n = AudioBufferNative.nativePinnedDrainCursorInto(
            pin, cursorId, slot.data, 0, slot.data.size,
          )
          // One look after the drain, the same as the pipeline workers': 1 means the finished
          // recording was read to its end, 0 that more may come (a finished recording is played to
          // its end even when its id is released meanwhile: the pin keeps the samples), -1 that
          // the buffer was released or moved while it still recorded.
          val atEnd = AudioBufferNative.nativePinnedInputAtEnd(pin, cursorId)
          if (atEnd < 0) {
            recycleSlot(slot)
            throw liveBufferGone(entry)
          }
          if (n > 0) {
            if (!enqueueFilledSlot(slot, n, gen)) {
              break
            }
            if (atEnd == 1) break
            continue
          }
          recycleSlot(slot)

          if (atEnd == 1) break

          drainLock.withLock {
            drainDataAvailable.await(DRAIN_WAIT_MS, TimeUnit.MILLISECONDS)
          }
        }
      } catch (e: OutOfMemoryError) {
        failOfflineOom("liveDrain", e)
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        failPipeline(e)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
      } finally {
        handles.close()
      }
      // If not interrupted by seek/destroy, signal end-of-stream
      if (!destroyed && terminalError == null && drainGeneration.get() == gen) {
        markSourceExhausted(gen)
      }
    }, "pcm-live-drain-$playerId").also {
      it.isDaemon = true
      try {
        it.start()
      } catch (e: Throwable) {
        // The thread never ran, so it cannot close the pin, cursor and listener itself.
        runCatching { handles.close() }
        throw e
      }
    }
  }

  /**
   * Seek to an absolute sample position. Stops current drain, flushes AudioTrack,
   * restarts drain from the new position.
   * With [forcePlay] it plays from the target even if the player was paused or ended.
   * @return true if seek succeeded
   */
  fun seekToSample(sampleIndex: Long, forcePlay: Boolean = false): Boolean {
    if (destroyed) return false
    seekLock.withLock {
      if (destroyed || terminalError != null) return false

      val wasPlaying =
        try {
          track.playState == AudioTrack.PLAYSTATE_PLAYING
        } catch (_: IllegalStateException) {
          false
        }
      stopPositionReporting()

      // 1. Increment generation to abort current drain threads
      drainGeneration.incrementAndGet()

      // 2. Wake drain threads and wait for them to finish
      drainLock.withLock { drainDataAvailable.signal() }
      joinDrainThreads()
      // A drain that failed while the seek waited for it left the player with its code: report
      // it (the same as a seek that finds the player failed before it starts).
      throwIfTerminalError()

      // 3. Clear queued audio chunks and reset watermark state.
      queueLock.withLock {
        clearBufferedQueueLocked()
        queueCanProduce.signalAll()
      }

      // 4. Flush AudioTrack (must be paused or stopped first)
      try {
        track.pause()
        track.flush()
      } catch (_: IllegalStateException) {
        return false
      }

      // 5. Reset cycle tracking
      headPosAtCycleStart = track.playbackHeadPosition.toLong()
      framesWrittenInCycle = 0
      seekPositionSamples = sampleIndex
      heldPositionSample = -1L
      endedEmitted.set(false)

      // 6. Restart drain from new position (queue fills while we may stay paused)
      try {
        if (offlineEntry != null) {
          startOfflineDrain(startSampleIndex = sampleIndex)
        } else if (liveEntry != null) {
          startLiveDrain(startAbsolutePos = sampleIndex)
        }
      } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
        // The live buffer was moved or released in the gap: the track is paused and flushed
        // with nothing queued, and the player now carries the code. The caller rejects with it.
        failPipeline(e)
        throw e
      }

      // 7. Preserve prior play/pause intent — seek must not auto-resume.
      if (wasPlaying || forcePlay) {
        try {
          track.play()
        } catch (_: IllegalStateException) {
          return false
        }
        startPositionReporting()
      }

      return true
    }
  }

  /**
   * Set the create-time start position. Call before [startPositionReporting]
   * and before a drain is started, so the first write and the first position
   * event already use [sampleIndex].
   */
  fun setStartPosition(sampleIndex: Long) {
    headPosAtCycleStart = try {
      track.playbackHeadPosition.toLong()
    } catch (_: IllegalStateException) {
      0L
    }
    framesWrittenInCycle = 0
    seekPositionSamples = sampleIndex.coerceAtLeast(0L)
  }

  /** Absolute playback sample index (seek base + frames played in this cycle). */
  private fun absolutePlaybackSample(): Long {
    if (destroyed || sampleRate <= 0) return seekPositionSamples
    val held = heldPositionSample
    if (held >= 0L) return held
    val headPos = try {
      track.playbackHeadPosition.toLong()
    } catch (_: IllegalStateException) {
      return seekPositionSamples
    }
    val framesPlayed = (headPos - headPosAtCycleStart).coerceAtLeast(0)
    return seekPositionSamples + framesPlayed
  }

  /** Get estimated playback position in microseconds. */
  fun getPositionUs(): Double {
    if (destroyed || sampleRate <= 0) return 0.0
    return absolutePlaybackSample().toDouble() / sampleRate * 1_000_000.0
  }

  /** `playing`, `paused` (also before the first resume) or `ended` (the end of the buffer was played). */
  fun statusState(): String = when {
    endedEmitted.get() -> "ended"
    track.playState == AudioTrack.PLAYSTATE_PLAYING -> "playing"
    else -> "paused"
  }

  fun pause() {
    if (destroyed) return
    stopPositionReporting()
    val wasPlaying = try {
      track.playState == AudioTrack.PLAYSTATE_PLAYING
    } catch (_: IllegalStateException) {
      false
    }
    track.pause()
    if (wasPlaying) holdSettledPosition()
  }

  /**
   * Wait until the head stops moving after a pause (it runs on by up to one mixer
   * period), then keep that sample as the paused position. A paused player reports
   * one position, whenever it is read.
   */
  private fun holdSettledPosition() {
    val start = System.nanoTime()
    var last = try {
      track.playbackHeadPosition.toLong()
    } catch (_: IllegalStateException) {
      return
    }
    var stableSince = start
    while (true) {
      try {
        Thread.sleep(POSITION_SETTLE_POLL_MS)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
        break
      }
      val now = System.nanoTime()
      val head = try {
        track.playbackHeadPosition.toLong()
      } catch (_: IllegalStateException) {
        break
      }
      if (head != last) {
        last = head
        stableSince = now
      } else if (now - stableSince >= POSITION_SETTLE_STABLE_NS) {
        break
      }
      if (now - start >= POSITION_SETTLE_MAX_NS) break
    }
    val played = (last - headPosAtCycleStart).coerceAtLeast(0)
    heldPositionSample = seekPositionSamples + played
  }

  /**
   * Resume after [pause]. Re-seeks to the current playhead before
   * [AudioTrack.play]: pause can leave the track buffer empty (OEM) or the
   * write thread parked after EOS-wait yield — re-seek refills from that sample.
   */
  fun resume() {
    if (destroyed) return
    // Already playing: nothing to do (a re-seek would restart the buffer).
    val playing = try {
      track.playState == AudioTrack.PLAYSTATE_PLAYING
    } catch (_: IllegalStateException) {
      false
    }
    if (playing) return
    val sample = absolutePlaybackSample()
    heldPositionSample = -1L
    // wasPlaying is false while paused; seek keeps pause, then we play.
    val seeked = seekToSample(sample)
    if (!seeked) {
      // A player that failed meanwhile carries the code: never play it in place.
      throwIfTerminalError()
      android.util.Log.w(
        "PcmPlayer",
        "resume seek failed playerId=$playerId sample=$sample; playing in place"
      )
    }
    try {
      track.play()
    } catch (_: IllegalStateException) {
      return
    }
    startPositionReporting()
  }

  fun startPositionReporting(intervalMs: Int = DEFAULT_POSITION_INTERVAL_MS) {
    if (destroyed) return
    positionIntervalMs.set(intervalMs.coerceIn(16, 250))
    if (!positionReporting.compareAndSet(false, true)) {
      return
    }
    positionThread = Thread({
      while (positionReporting.get() && !destroyed) {
        try {
          if (track.playState == AudioTrack.PLAYSTATE_PLAYING) {
            onPosition?.invoke(getPositionUs())
          }
        } catch (_: Exception) {
          break
        }
        try {
          Thread.sleep(positionIntervalMs.get().toLong())
        } catch (_: InterruptedException) {
          break
        }
      }
    }, "pcm-pos-$playerId").also {
      it.isDaemon = true
      it.start()
    }
  }

  fun stopPositionReporting() {
    positionReporting.set(false)
    val thread = positionThread
    positionThread = null
    if (thread != null && Thread.currentThread() != thread) {
      try {
        thread.join(200)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
      }
    }
  }

  fun destroy() {
    if (!cleanupStarted.compareAndSet(false, true)) return
    destroyed = true
    stopPositionReporting()

    // Increment generation to stop drain threads
    drainGeneration.incrementAndGet()
    drainLock.withLock { drainDataAvailable.signal() }

    queueLock.withLock {
      clearBufferedQueueLocked()
      writeThreadStop.set(true)
      queueHasData.signalAll()
      queueCanProduce.signalAll()
    }

    joinDrainThreads()

    if (Thread.currentThread() != writeThread) {
      try {
        writeThread.join(1000)
      } catch (_: InterruptedException) {
        Thread.currentThread().interrupt()
      }
    }


    try { track.stop() } catch (_: IllegalStateException) {}
    try { track.flush() } catch (_: IllegalStateException) {}
    try { track.release() } catch (_: Exception) {}
    onEnded = null
    onTerminalError = null
    onPosition = null
  }

  private fun joinDrainThreads() {
    try {
      liveDrainThread?.join(1000)
    } catch (_: InterruptedException) {
      Thread.currentThread().interrupt()
    }
    liveDrainThread = null

    try {
      offlineDrainThread?.join(1000)
    } catch (_: InterruptedException) {
      Thread.currentThread().interrupt()
    }
    offlineDrainThread = null
  }

  private fun throwIfTerminalError() {
    val err = terminalError ?: return
    throw (err.cause as? com.sherpaonnx.audio.pipeline.PipelineAudioException)
      ?: com.sherpaonnx.audio.pipeline.PipelineAudioException(err.code, err.message)
  }

  private fun liveBufferGone(entry: LiveEntry) =
    com.sherpaonnx.audio.pipeline.PipelineAudioException(
      com.sherpaonnx.audio.pipeline.PipelineAudioErrorCodes.BUFFER_INVALIDATED,
      "Live buffer was moved or released: ${entry.bufferId}",
    )

  /**
   * Called by the write thread when EOS_MARKER is dequeued. Waits for AudioTrack to
   * finish playing all written frames, then fires onEnded.
   *
   * Contracts:
   * - Pause mid-buffer is not EOS ([AudioTrack.PLAYSTATE_PAUSED] while frames remain).
   * - EOS with [framesWrittenInCycle] == 0 is a seek/restart race (drain exhausted
   *   before any write in this generation) — never emit ended for that.
   */
  private fun handleSourceExhausted() {
    val gen = drainGeneration.get()
    val targetFrames = framesWrittenInCycle
    if (targetFrames <= 0L) {
      // Seek/restart race: EOS before any write in this generation.
      return
    }
    // Wait for AudioTrack to finish playing all written frames (or destroy/seek).
    while (!destroyed && drainGeneration.get() == gen) {
      val headPos = try {
        track.playbackHeadPosition.toLong()
      } catch (_: IllegalStateException) {
        return
      }
      val played = (headPos - headPosAtCycleStart).coerceAtLeast(0)
      if (played >= targetFrames) {
        break
      }
      val playState = try {
        track.playState
      } catch (_: IllegalStateException) {
        return
      }
      when (playState) {
        AudioTrack.PLAYSTATE_PAUSED -> {
          // Pause is not EOS. Yield; [resume] re-seeks and refills the buffer.
          return
        }
        AudioTrack.PLAYSTATE_PLAYING -> {
          try {
            Thread.sleep(20)
          } catch (_: InterruptedException) {
            return
          }
        }
        else -> {
          // STOPPED / uninitialized without finishing — do not emit ended.
          return
        }
      }
    }
    if (destroyed || drainGeneration.get() != gen) {
      return
    }
    val headPos = try {
      track.playbackHeadPosition.toLong()
    } catch (_: IllegalStateException) {
      return
    }
    val played = (headPos - headPosAtCycleStart).coerceAtLeast(0)
    if (played < targetFrames) {
      return
    }
    if (endedEmitted.compareAndSet(false, true)) {
      android.util.Log.i(
        "PcmPlayer",
        "ended playerId=$playerId gen=$gen targetFrames=$targetFrames played=$played"
      )
      stopPositionReporting()
      onEnded?.invoke()
    }
  }
}
