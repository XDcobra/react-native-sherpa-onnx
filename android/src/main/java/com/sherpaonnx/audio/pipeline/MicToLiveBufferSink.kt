package com.sherpaonnx.audio.pipeline

import android.content.Context
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioRecord
import android.media.AudioRecordingConfiguration
import android.media.MediaRecorder
import android.os.Build
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import android.util.Log
import com.sherpaonnx.audio.session.AudioInputKinds
import com.sherpaonnx.audio.session.PaAudioSessionCoordinator
import java.util.concurrent.Executors
import java.util.concurrent.ScheduledExecutorService
import java.util.concurrent.TimeUnit
import kotlin.concurrent.thread

/** The mic could not be started or resumed. */
class MicCaptureException(message: String, cause: Throwable? = null) : Exception(message, cause)

/** Input device the mic is routed to (ids and kinds match `listAvailableInputDevices`). */
data class MicInputInfo(val id: String, val name: String, val kind: String)

/** Capture events; called from the capture, watchdog or main thread. */
interface MicCaptureListener {
  fun onInputChanged(input: MicInputInfo?, reason: String)
  /** The capture paused: reason `user`, `interruption` or `input_lost`. Nothing is appended. */
  fun onPaused(reason: String)
  fun onResumed()
  fun onInterruptionEnded(shouldResume: Boolean)
  /** The input is lost; the capture is paused (reason `input_lost`), what was recorded stays. */
  fun onError(code: String, message: String)
}

/**
 * Native mic → live ring (no JS roundtrip). Prod AudioRecord = VOICE_RECOGNITION classic.
 * Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (D-A4).
 *
 * The capture survives input changes (the recorder follows the route), rebuilds the recorder
 * when it dies or stalls (one try, then [MicCaptureListener.onError]), and pauses while another
 * app holds the mic (silenced client) until [resume].
 */
class MicToLiveBufferSink(
  private val context: Context,
  private val liveEntry: LiveEntry,
  private val listener: MicCaptureListener? = null,
  private val logTag: String = "MicToLiveBufferSink"
) {
  companion object {
    // Prefer 16 kHz first so capture often matches live SR (skip resample).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #6).
    private val CAPTURE_RATES = intArrayOf(16000, 44100, 48000)
    const val ERROR_INPUT_LOST = "AUDIO_MIC_INPUT_LOST"
    private const val WATCHDOG_TICK_MS = 250L
    const val REASON_USER = "user"
    const val REASON_INTERRUPTION = "interruption"
    const val REASON_INPUT_LOST = "input_lost"
  }

  private enum class Outcome { STOPPED, REBUILD, LOST }

  @Volatile
  private var running = false
  @Volatile
  private var audioRecord: AudioRecord? = null
  private var captureThread: Thread? = null
  @Volatile
  private var lastRoutedInputDeviceId: Int = -1

  // Non-null while paused: "user", "interruption" (another app holds the mic: silenced client,
  // reads continue but nothing is appended) or "input_lost" (no recorder). Left by resume().
  @Volatile
  private var pauseReason: String? = null
  @Volatile
  private var silenced = false
  @Volatile
  private var rebuildRequested = false
  @Volatile
  private var failRequest: String? = null
  @Volatile
  private var lastDataMs = 0L
  @Volatile
  private var lastReportedInputId: String? = null

  private val policy = MicRecoveryPolicy()
  private val mainHandler = Handler(Looper.getMainLooper())
  private val audioManager = context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
  private var watchdog: ScheduledExecutorService? = null
  private var recordingCallback: AudioManager.AudioRecordingCallback? = null

  private val targetRate: Int get() = liveEntry.sampleRate

  fun start() {
    if (running) {
      Log.w(logTag, "start: already running")
      return
    }
    val first = createRecord()

    // Register mic intent with coordinator and apply preferred device
    PaAudioSessionCoordinator.acquireIntent(
      PaAudioSessionCoordinator.Intent(ownerId = "mic", needsInput = true, needsOutput = false)
    )
    running = true
    pauseReason = null
    silenced = false
    rebuildRequested = false
    failRequest = null
    lastReportedInputId = null
    audioRecord = first.first

    captureThread = thread(name = "MicToLiveBuffer-${liveEntry.bufferId}") {
      var next: Pair<AudioRecord, Int>? = first
      try {
        while (running && liveEntry.state == LiveEntry.State.RECORDING) {
          if (pauseReason == REASON_INPUT_LOST) {
            // No recorder; resume() clears the reason and a new recorder is built.
            Thread.sleep(50)
            continue
          }
          val current = next ?: try {
            createRecord()
          } catch (e: MicCaptureException) {
            Log.e(logTag, "rebuild failed: ${e.message}")
            fail("The microphone could not be restarted: ${e.message}")
            continue
          }
          next = null
          val outcome = captureWith(current.first, current.second)
          if (outcome == Outcome.STOPPED) break
        }
      } catch (e: Exception) {
        if (running) {
          Log.e(logTag, "Capture thread error", e)
          fail(e.message ?: "Capture error")
        }
      } finally {
        shutdownWatchdog()
        unregisterRecordingCallback()
        val rec = audioRecord
        if (rec != null) releaseRecord(rec)
        audioRecord = null
        lastRoutedInputDeviceId = -1
        liveEntry.flushFramesAppendedEvents()
      }
    }
    registerRecordingCallback()
    startWatchdog()
  }

  /** Pauses the capture (same buffer, same stream); [resume] continues it. */
  fun pause() {
    if (!running) throw MicCaptureException("No microphone capture to pause")
    if (pauseReason != null) return
    pauseReason = REASON_USER
    listener?.onPaused(REASON_USER)
  }

  /** Resumes a paused capture in the same buffer, whatever the pause reason. */
  fun resume() {
    if (!running) throw MicCaptureException("No microphone capture to resume")
    val reason = pauseReason ?: return
    if (reason == REASON_INTERRUPTION && silenced) {
      throw MicCaptureException("The microphone is still used by another app")
    }
    lastDataMs = SystemClock.elapsedRealtime()
    policy.onData()
    // A failure or rebuild requested by the watchdog while the old recorder was dying is stale
    // now; left set, the new recorder would be failed again at once ("no audio") whatever input
    // it records from.
    failRequest = null
    rebuildRequested = false
    pauseReason = null
    listener?.onResumed()
  }

  /** `idle`-less state of a running sink: the pause reason, or null while recording. */
  val currentPauseReason: String? get() = pauseReason

  fun stop() {
    running = false
    val record = audioRecord
    if (record != null) {
      try { record.stop() } catch (_: Exception) {}
      PaAudioSessionCoordinator.unregisterRecord(record)
    }
    captureThread?.join(2000)
    captureThread = null
    audioRecord = null
    lastRoutedInputDeviceId = -1
    shutdownWatchdog()
    unregisterRecordingCallback()
    liveEntry.flushFramesAppendedEvents()
    PaAudioSessionCoordinator.releaseIntent("mic")
  }

  fun currentRoutedDeviceId(): Int? {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) return null
    val routed = audioRecord?.routedDevice?.id
    if (routed != null) return routed
    return if (lastRoutedInputDeviceId >= 0) lastRoutedInputDeviceId else null
  }

  val isRunning: Boolean get() = running
  val liveBufferId: String get() = liveEntry.bufferId

  // ── recorder ──────────────────────────────────────────────────────────

  /** Creates an initialized recorder; returns it with its capture rate. */
  private fun createRecord(): Pair<AudioRecord, Int> {
    val bufferSizeBytes = (0.1 * targetRate).toInt() * 2 // 100ms of 16-bit mono

    val captureRate = CAPTURE_RATES.firstOrNull { rate ->
      val size = AudioRecord.getMinBufferSize(rate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
      size != AudioRecord.ERROR && size != AudioRecord.ERROR_BAD_VALUE
    } ?: 44100

    val minBuf = AudioRecord.getMinBufferSize(captureRate, AudioFormat.CHANNEL_IN_MONO, AudioFormat.ENCODING_PCM_16BIT)
    val bufSize = minBuf.coerceAtLeast(bufferSizeBytes)

    val record = try {
      // Prod source (D-A4): VOICE_RECOGNITION; PERF_MODE_LOW_LATENCY skipped (no win).
      AudioRecord(
        MediaRecorder.AudioSource.VOICE_RECOGNITION,
        captureRate,
        AudioFormat.CHANNEL_IN_MONO,
        AudioFormat.ENCODING_PCM_16BIT,
        bufSize
      )
    } catch (e: SecurityException) {
      Log.e(logTag, "RECORD_AUDIO permission not granted", e)
      throw MicCaptureException("RECORD_AUDIO permission not granted", e)
    } catch (e: Exception) {
      throw MicCaptureException(e.message ?: "AudioRecord failed to create", e)
    }

    if (record.state != AudioRecord.STATE_INITIALIZED) {
      Log.e(logTag, "AudioRecord not initialized")
      record.release()
      throw MicCaptureException("AudioRecord failed to initialize")
    }
    return Pair(record, captureRate)
  }

  private fun releaseRecord(record: AudioRecord) {
    try { record.stop() } catch (_: Exception) {}
    PaAudioSessionCoordinator.unregisterRecord(record)
    try { record.release() } catch (_: Exception) {}
  }

  @Suppress("DEPRECATION")
  private fun attach(record: AudioRecord) {
    PaAudioSessionCoordinator.applyPreferredDevice(record)
    record.addOnRoutingChangedListener(
      AudioRecord.OnRoutingChangedListener { rec -> onRoutingChanged(rec) },
      mainHandler
    )
  }

  private fun routedInfo(record: AudioRecord): MicInputInfo? {
    val device = record.routedDevice ?: return null
    return MicInputInfo(
      device.id.toString(),
      PaAudioSessionCoordinator.inputName(context, device.id) ?: device.productName?.toString() ?: "Input ${device.id}",
      AudioInputKinds.kindOf(device.type)
    )
  }

  private fun onRoutingChanged(record: AudioRecord) {
    if (!running || record !== audioRecord) return
    val info = routedInfo(record)
    if (info == null) {
      // No route right now. When no input device exists at all the mic is gone.
      val anyInput = audioManager.getDevices(AudioManager.GET_DEVICES_INPUTS).isNotEmpty()
      if (!anyInput) requestFail("No audio input is available any more")
      return
    }
    lastRoutedInputDeviceId = info.id.toInt()
    if (info.id != lastReportedInputId) {
      lastReportedInputId = info.id
      listener?.onInputChanged(info, "routeChange")
    }
  }

  /** Reads one recorder until it stops, fails or a rebuild / failure is requested. */
  private fun captureWith(record: AudioRecord, captureRate: Int): Outcome {
    audioRecord = record
    val shortBuf = ShortArray(maxOf(1, (0.1 * captureRate).toInt()))
    attach(record)
    try {
      try {
        record.startRecording()
      } catch (e: IllegalStateException) {
        Log.e(logTag, "startRecording failed: ${e.message}")
        return handleRecorderFailure("startRecording failed: ${e.message}")
      }
      if (record.recordingState != AudioRecord.RECORDSTATE_RECORDING) {
        return handleRecorderFailure("The microphone is in use by another process")
      }
      lastDataMs = SystemClock.elapsedRealtime()
      val routed = routedInfo(record)
      if (routed != null) {
        lastRoutedInputDeviceId = routed.id.toInt()
        if (lastReportedInputId != null && lastReportedInputId != routed.id) {
          listener?.onInputChanged(routed, "rebuild")
        }
        lastReportedInputId = routed.id
      }

      while (running && liveEntry.state == LiveEntry.State.RECORDING) {
        failRequest?.let {
          failRequest = null
          fail(it)
          return Outcome.LOST
        }
        if (pauseReason == REASON_USER) {
          // Free the microphone while the app has paused the capture.
          try { record.stop() } catch (_: Exception) {}
          while (running && pauseReason == REASON_USER) Thread.sleep(50)
          if (!running) break
          if (pauseReason == REASON_INPUT_LOST) return Outcome.LOST
          try {
            record.startRecording()
          } catch (e: IllegalStateException) {
            return handleRecorderFailure("startRecording failed: ${e.message}")
          }
          lastDataMs = SystemClock.elapsedRealtime()
          continue
        }
        if (rebuildRequested) {
          rebuildRequested = false
          return Outcome.REBUILD
        }
        if (record.recordingState != AudioRecord.RECORDSTATE_RECORDING) {
          return handleRecorderFailure("The recorder stopped by itself")
        }
        val read = record.read(shortBuf, 0, shortBuf.size)
        if (read < 0) {
          if (!running) break
          if (failRequest != null || rebuildRequested) continue
          return handleRecorderFailure("AudioRecord.read failed ($read)")
        }
        if (read == 0) continue

        lastDataMs = SystemClock.elapsedRealtime()
        policy.onData()
        if (pauseReason != null) continue

        // Keep Int16 until C (÷32768 in pa_append_int16); resample in Int16 if needed.
        val int16Samples =
          if (captureRate != targetRate) {
            Resampler.resampleInt16(shortBuf.copyOf(read), captureRate, targetRate)
          } else if (read == shortBuf.size) {
            shortBuf
          } else {
            shortBuf.copyOf(read)
          }

        when (
          liveEntry.tryAppendInt16Samples(
            int16Samples,
            targetRate,
            LiveAppendOrigin.Ingress(LiveAudioIngressSource.MIC),
          )
        ) {
          LiveEntry.AppendResult.APPENDED -> Unit
          LiveEntry.AppendResult.BUFFER_FINALIZED -> {
            running = false
            break
          }
        }
      }
    } finally {
      releaseRecord(record)
      audioRecord = null
    }
    return Outcome.STOPPED
  }

  private fun handleRecorderFailure(message: String): Outcome {
    Log.w(logTag, "recorder failure: $message")
    return when (policy.onRecorderFailure()) {
      MicRecoveryPolicy.Action.FAIL -> {
        fail(message)
        Outcome.LOST
      }
      else -> Outcome.REBUILD
    }
  }

  // ── failure ───────────────────────────────────────────────────────────

  /** The input is lost: pause with reason `input_lost`; everything recorded so far stays. */
  private fun fail(message: String) {
    if (!running) return
    Log.e(logTag, "capture lost: $message")
    pauseReason = REASON_INPUT_LOST
    failRequest = null
    rebuildRequested = false
    // A preferred input that ends in input_lost is dropped, so the failed choice does not stick to
    // resume or to the next recording (both use the system default); the error names it.
    val dropped = PaAudioSessionCoordinator.clearPreferredInput()
    val reported = if (dropped != null) "$message (preferred input $dropped was cleared)" else message
    listener?.onError(ERROR_INPUT_LOST, reported)
    listener?.onPaused(REASON_INPUT_LOST)
  }

  /** From other threads: the capture thread performs [fail]. */
  private fun requestFail(message: String) {
    failRequest = message
    audioRecord?.let { try { it.stop() } catch (_: Exception) {} }
  }

  // ── watchdog ──────────────────────────────────────────────────────────

  private fun startWatchdog() {
    shutdownWatchdog()
    val executor = Executors.newSingleThreadScheduledExecutor { r -> Thread(r, "MicWatchdog").apply { isDaemon = true } }
    executor.scheduleWithFixedDelay({
      try {
        if (!running) return@scheduleWithFixedDelay
        when (policy.checkStall(SystemClock.elapsedRealtime(), lastDataMs, pauseReason != null)) {
          MicRecoveryPolicy.Action.NONE -> Unit
          MicRecoveryPolicy.Action.REBUILD -> {
            Log.w(logTag, "watchdog: no audio, rebuilding the recorder")
            lastDataMs = SystemClock.elapsedRealtime()
            rebuildRequested = true
            audioRecord?.let { try { it.stop() } catch (_: Exception) {} }
          }
          MicRecoveryPolicy.Action.FAIL -> {
            requestFail("The microphone delivered no audio and a rebuild did not help")
          }
        }
      } catch (e: Exception) {
        Log.w(logTag, "watchdog tick failed: ${e.message}")
      }
    }, WATCHDOG_TICK_MS, WATCHDOG_TICK_MS, TimeUnit.MILLISECONDS)
    watchdog = executor
  }

  private fun shutdownWatchdog() {
    watchdog?.shutdownNow()
    watchdog = null
  }

  // ── interruption (another app holds the mic) ──────────────────────────

  private fun registerRecordingCallback() {
    val callback = object : AudioManager.AudioRecordingCallback() {
      override fun onRecordingConfigChanged(configs: MutableList<AudioRecordingConfiguration>) {
        if (Build.VERSION.SDK_INT < Build.VERSION_CODES.Q) return
        val sessionId = audioRecord?.audioSessionId ?: return
        val mine = configs.firstOrNull { it.clientAudioSessionId == sessionId } ?: return
        val nowSilenced = mine.isClientSilenced
        if (nowSilenced == silenced) return
        silenced = nowSilenced
        if (nowSilenced) {
          if (pauseReason == null) {
            pauseReason = REASON_INTERRUPTION
            listener?.onPaused(REASON_INTERRUPTION)
          }
        } else if (pauseReason == REASON_INTERRUPTION) {
          // Not resumed automatically: the app decides (resume or stop).
          listener?.onInterruptionEnded(true)
        }
      }
    }
    recordingCallback = callback
    audioManager.registerAudioRecordingCallback(callback, mainHandler)
  }

  private fun unregisterRecordingCallback() {
    recordingCallback?.let {
      try { audioManager.unregisterAudioRecordingCallback(it) } catch (_: Exception) {}
    }
    recordingCallback = null
  }
}
