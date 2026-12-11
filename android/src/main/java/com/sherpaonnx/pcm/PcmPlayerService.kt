package com.sherpaonnx.pcm

import android.content.Context
import android.media.AudioDeviceInfo
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.os.Build
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.sherpaonnx.audio.pipeline.PipelineAudioRegistry
import com.sherpaonnx.errors.OfflineOomError
import com.sherpaonnx.errors.StartCodesId
import com.sherpaonnx.livePipeline.LiveBufKind
import com.sherpaonnx.livePipeline.LiveBufRole
import com.sherpaonnx.livePipeline.LiveBufferSpec
import com.sherpaonnx.livePipeline.LiveStartSpec
import com.sherpaonnx.livePipeline.withLiveStart
import com.sherpaonnx.audio.session.PaAudioSessionCoordinator
import java.util.concurrent.atomic.AtomicLong

internal class PcmPlayerService(
  private val context: Context,
) {
  private val registry = PcmPlayerRegistry()
  private val audioManager: AudioManager by lazy {
    context.getSystemService(Context.AUDIO_SERVICE) as AudioManager
  }

  /** Callback to emit pcmPlayerEnded events to JS. Set by the module. */
  var onPlayerEnded: ((playerId: String, bufferId: String) -> Unit)? = null

  /** Callback to emit pcmPlayerPosition events to JS while playing. */
  var onPlayerPosition: ((playerId: String, bufferId: String, positionUs: Double) -> Unit)? = null

  fun create(
    playerId: String,
    audioBufferId: String,
    volume: Double,
    startAtUs: Double,
    autoplay: Boolean,
    promise: Promise
  ) {
    var intentId: String? = null
    var intentAcquired = false
    var createdTrack: AudioTrack? = null
    var createdSession: PcmPlayerSession? = null
    try {
      if (Build.VERSION.SDK_INT < Build.VERSION_CODES.LOLLIPOP) {
        promise.reject("PCM_PLAYER_INVALID_CONFIG", "PCM playback requires API 21+")
        return
      }

      if (playerId.isBlank()) {
        promise.reject("PCM_PLAYER_INVALID_CONFIG", "playerId is required")
        return
      }

      // The buffer, in one shared check (one native call): a live or an offline audio buffer
      // (classified natively), not moved, mono (the player renders mono only). A live one gets its
      // pin and cursor here, the cursor at the create-time start position: negative (or NaN)
      // means "not set"; offline clamps to [0, numSamples], live to the retained window. A
      // finished live buffer is accepted by design.
      promise.withLiveStart(PCM_START, arrayOf(audioBufferId), startUs = doubleArrayOf(startAtUs)) { lease ->
        val sr = lease.sampleRate(0)
        val liveEntry =
          if (lease.kind(0) == LiveBufKind.LIVE_AUDIO) PipelineAudioRegistry.liveHandle(audioBufferId, sr) else null
        val offlineEntry = if (liveEntry == null) PipelineAudioRegistry.getOffline(audioBufferId) else null
        if (liveEntry == null && offlineEntry == null) {
          // Only an offline buffer can be missing here (released right after the check): a live one is
          // pinned by the lease and its handle is always found.
          promise.reject(BUFFER_NOT_FOUND, "Audio buffer not found: $audioBufferId")
          return
        }
        val ch = 1
        if (sr <= 0) {
          promise.reject("PCM_PLAYER_INVALID_CONFIG", "sampleRate must be > 0")
          return
        }
        val clampedVolume = volume.toFloat().coerceIn(0f, 1f)
        val startSample = lease.startSample(0).takeIf { it >= 0 }

        val channelConfig = AudioFormat.CHANNEL_OUT_MONO
        val audioFormat = AudioFormat.Builder()
          .setSampleRate(sr)
          .setChannelMask(channelConfig)
          .setEncoding(AudioFormat.ENCODING_PCM_FLOAT)
          .build()
        val minBufferSize = AudioTrack.getMinBufferSize(sr, channelConfig, AudioFormat.ENCODING_PCM_FLOAT)
        if (minBufferSize == AudioTrack.ERROR || minBufferSize == AudioTrack.ERROR_BAD_VALUE) {
          promise.reject("PCM_PLAYER_INVALID_CONFIG", "Invalid buffer size for PCM player")
          return
        }
        val attributes = AudioAttributes.Builder()
          .setUsage(AudioAttributes.USAGE_MEDIA)
          .setContentType(AudioAttributes.CONTENT_TYPE_SPEECH)
          .build()
        val track = AudioTrack(
          attributes, audioFormat, minBufferSize,
          AudioTrack.MODE_STREAM, AudioManager.AUDIO_SESSION_ID_GENERATE
        )
        createdTrack = track

        track.setVolume(clampedVolume)

        // One intent per session: a replaced player's late cleanup cannot drop the new player's.
        intentId = "pcm:$playerId:${nextIntentOrdinal.incrementAndGet()}"
        // Register PCM player intent with coordinator and apply preferred device
        PaAudioSessionCoordinator.acquireIntent(
          PaAudioSessionCoordinator.Intent(ownerId = intentId, needsInput = false, needsOutput = true)
        )
        intentAcquired = true
        PaAudioSessionCoordinator.applyPreferredDevice(track)

        val session = PcmPlayerSession(
          playerId = playerId,
          bufferId = audioBufferId,
          sampleRate = sr,
          channels = ch,
          track = track,
          intentId = intentId,
          offlineEntry = offlineEntry,
          liveEntry = liveEntry,
        )
        createdSession = session
        // Wire up the onEnded callback to emit events to JS
        session.onEnded = {
          onPlayerEnded?.invoke(session.playerId, session.bufferId)
        }
        session.onPosition = { positionUs ->
          onPlayerPosition?.invoke(session.playerId, session.bufferId, positionUs)
        }
        session.onTerminalError = fun(code, message) {
          Log.e(TAG, "PCM player terminal error playerId=$playerId code=$code message=$message")
          // The session stays registered with its error: later calls reject with the code and the
          // app destroys the player. Playback resources are freed now, on their own thread: this
          // callback runs on a drain thread, and destroy() waits for the drain threads to end.
          Thread({
            releaseSession(session)
          }, "pcm-terminal-cleanup-$playerId").also {
            it.isDaemon = true
            it.start()
          }
        }

        // Replace an existing player with the same ID so its native resources are not leaked. The
        // new intent is already held, so releasing the old one does not drop audio focus in between.
        registry.put(session)?.let { releaseSession(it) }
        // Set the start position before the first tick and the first write, so
        // nothing from 0 is played or reported.
        if (startSample != null) {
          session.setStartPosition(startSample)
        }
        if (autoplay) {
          track.play()
          session.startPositionReporting()
        }
        // autoplay == false: the track stays stopped while the drain primes it;
        // resume() re-seeks to the start position and starts playback.

        if (liveEntry != null) {
          // The session owns the start's pin and cursor from here (the cursor is at the start).
          session.startLiveDrain(acquired = AcquiredLiveCursor(lease.claimPin(0), lease.claimCursor(0)))
        } else if (offlineEntry != null) {
          session.startOfflineDrain(startSampleIndex = startSample ?: 0L)
        }

        val createError = session.terminalErrorSnapshot()
        if (createError != null) {
          registry.remove(playerId)?.let { releaseSession(it) }
          promise.reject(createError.first, createError.second, session.terminalErrorCause())
          return
        }

        promise.resolve(null)
      }
    } catch (e: OutOfMemoryError) {
      try {
        val session = createdSession
        if (session != null && registry.remove(playerId, session)) {
          releaseSession(session)
        } else {
          createdSession?.destroy()
          createdTrack?.let { PaAudioSessionCoordinator.unregisterTrack(it) }
          // A track no session owns yet is released here.
          if (createdSession == null) {
            try {
              createdTrack?.release()
            } catch (_: Exception) {
            }
          }
        }
      } catch (_: Exception) {
      } finally {
        if (intentAcquired) {
          intentId?.let { PaAudioSessionCoordinator.releaseIntent(it) }
        }
      }
      Log.e(TAG, "Failed to create PCM player due to OOM: $playerId", e)
      promise.reject(
        "PCM_PLAYER_OUT_OF_MEMORY",
        OfflineOomError.message("playback"),
        e
      )
    } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
      // The live buffer was moved or released before the drain could open its cursor.
      try {
        val session = createdSession
        if (session != null && registry.remove(playerId, session)) {
          releaseSession(session)
        } else {
          createdSession?.destroy()
          createdTrack?.let { PaAudioSessionCoordinator.unregisterTrack(it) }
          // A track no session owns yet is released here.
          if (createdSession == null) {
            try {
              createdTrack?.release()
            } catch (_: Exception) {
            }
          }
        }
      } catch (_: Exception) {
      } finally {
        if (intentAcquired) {
          intentId?.let { PaAudioSessionCoordinator.releaseIntent(it) }
        }
      }
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      try {
        val session = createdSession
        if (session != null && registry.remove(playerId, session)) {
          releaseSession(session)
        } else {
          createdSession?.destroy()
          createdTrack?.let { PaAudioSessionCoordinator.unregisterTrack(it) }
          // A track no session owns yet is released here.
          if (createdSession == null) {
            try {
              createdTrack?.release()
            } catch (_: Exception) {
            }
          }
        }
      } catch (_: Exception) {
      } finally {
        if (intentAcquired) {
          intentId?.let { PaAudioSessionCoordinator.releaseIntent(it) }
        }
      }
      Log.e(TAG, "Failed to create PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_INVALID_CONFIG", "Failed to create PCM player: ${e.message}", e)
    }
  }

  fun listAvailableOutputDevices(promise: Promise) {
    try {
      val devices = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
        audioManager.getDevices(AudioManager.GET_DEVICES_OUTPUTS).toList()
      } else {
        emptyList()
      }

      val routedDeviceId = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
        registry.snapshotSessions().firstNotNullOfOrNull { session ->
          session.track.routedDevice?.id
        }
      } else {
        null
      }

      val defaultOutputId = devices.firstOrNull { isDefaultOutputDevice(it) }?.id
        ?: devices.firstOrNull()?.id
      val selectedOutputId = routedDeviceId ?: defaultOutputId

      val out = Arguments.createArray()
      for (device in devices) {
        val map = Arguments.createMap()
        map.putString("id", device.id.toString())
        map.putString("name", device.productName?.toString() ?: "Output ${device.id}")
        map.putString("kind", normalizeOutputKind(device.type))
        map.putBoolean("selected", selectedOutputId != null && device.id == selectedOutputId)
        map.putBoolean("default", isDefaultOutputDevice(device))
        map.putBoolean("canSelect", Build.VERSION.SDK_INT >= Build.VERSION_CODES.M)
        out.pushMap(map)
      }

      promise.resolve(out)
    } catch (e: Exception) {
      promise.reject("PCM_PLAYER_FAILED", "Failed to list output devices: ${e.message}", e)
    }
  }

  fun pause(playerId: String, promise: Promise) {
    val session = registry[playerId] ?: return rejectNotFound(playerId, promise)
    if (rejectIfTerminalError(session, promise)) return
    if (session.destroyed) return rejectDestroyed(playerId, promise)
    try {
      session.pause()
      promise.resolve(null)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to pause PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to pause PCM player: ${e.message}", e)
    }
  }

  fun resume(playerId: String, promise: Promise) {
    val session = registry[playerId] ?: return rejectNotFound(playerId, promise)
    if (rejectIfTerminalError(session, promise)) return
    if (session.destroyed) return rejectDestroyed(playerId, promise)
    try {
      session.resume()
      promise.resolve(null)
    } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
      // The buffer failed while the playhead was re-seeked: the player carries the code.
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to resume PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to resume PCM player: ${e.message}", e)
    }
  }

  fun seekTo(playerId: String, positionUs: Double, promise: Promise) {
    val session = registry[playerId] ?: return rejectNotFound(playerId, promise)
    if (rejectIfTerminalError(session, promise)) return
    if (session.destroyed) return rejectDestroyed(playerId, promise)
    try {
      val sampleIndex = ((positionUs / 1_000_000.0) * session.sampleRate).toLong().coerceAtLeast(0)

      // Validate seek range for live buffers
      val live = session.liveEntry
      if (live != null) {
        val oldest = live.oldestAvailablePos()
        val newest = live.totalSamplesWritten
        if (sampleIndex < oldest || sampleIndex > newest) {
          promise.reject("PCM_PLAYER_SEEK_OUT_OF_RANGE",
            "Seek position $positionUs us (sample $sampleIndex) is outside available range [$oldest, $newest]")
          return
        }
      }

      // Validate seek range for offline buffers
      val offline = session.offlineEntry
      if (offline != null && sampleIndex > offline.numSamples) {
        // Clamp to end rather than reject for offline
        if (!session.seekToSample(offline.numSamples.toLong())) {
          if (rejectIfTerminalError(session, promise)) return
          promise.reject("PCM_PLAYER_FAILED", "Seek failed for player: $playerId")
          return
        }
        promise.resolve(null)
        return
      }

      if (!session.seekToSample(sampleIndex)) {
        if (rejectIfTerminalError(session, promise)) return
        promise.reject("PCM_PLAYER_FAILED", "Seek failed for player: $playerId")
        return
      }
      promise.resolve(null)
    } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
      // The live buffer was moved or released while the seek restarted the drain.
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to seek PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to seek PCM player: ${e.message}", e)
    }
  }

  fun restart(playerId: String, promise: Promise) {
    val session = registry[playerId] ?: return rejectNotFound(playerId, promise)
    if (rejectIfTerminalError(session, promise)) return
    if (session.destroyed) return rejectDestroyed(playerId, promise)
    try {
      val startPos = if (session.liveEntry != null) {
        session.liveEntry.oldestAvailablePos()
      } else {
        0L
      }
      // restart() plays from the start whatever the state was (playing, paused or ended).
      if (!session.seekToSample(startPos, forcePlay = true)) {
        if (rejectIfTerminalError(session, promise)) return
        promise.reject("PCM_PLAYER_FAILED", "Restart failed for player: $playerId")
        return
      }
      promise.resolve(null)
    } catch (e: com.sherpaonnx.audio.pipeline.PipelineAudioException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to restart PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to restart PCM player: ${e.message}", e)
    }
  }

  fun getStatus(playerId: String, promise: Promise) {
    val session = registry[playerId] ?: return rejectNotFound(playerId, promise)
    if (rejectIfTerminalError(session, promise)) return
    if (session.destroyed) return rejectDestroyed(playerId, promise)
    try {
      val map = Arguments.createMap()
      map.putString("playerId", session.playerId)
      map.putString("bufferId", session.bufferId)
      map.putString("state", session.statusState())
      map.putDouble("positionUs", session.getPositionUs())
      promise.resolve(map)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to get status for PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to get status: ${e.message}", e)
    }
  }

  fun destroy(playerId: String, promise: Promise) {
    val session = registry.remove(playerId)
    if (session == null) {
      promise.resolve(null) // idempotent
      return
    }
    try {
      releaseSession(session)
      promise.resolve(null)
    } catch (e: Exception) {
      Log.e(TAG, "Failed to destroy PCM player: $playerId", e)
      promise.reject("PCM_PLAYER_FAILED", "Failed to destroy PCM player: ${e.message}", e)
    }
  }

  fun shutdown() {
    val sessions = registry.snapshotSessions()
    for (session in sessions) {
      val playerId = session.playerId
      val removed = registry.remove(playerId) ?: continue
      releaseSession(removed)
    }
  }

  /**
   * Map a create-time start position in microseconds to a sample index, or null when
   * not set (negative or NaN). Offline buffers clamp to `[0, numSamples]`,
   * live buffers to the retained ring window `[oldest, totalSamplesWritten]`.
   */

  private fun findOutputDeviceById(deviceId: Int): AudioDeviceInfo? {
    if (Build.VERSION.SDK_INT < Build.VERSION_CODES.M) return null
    return audioManager
      .getDevices(AudioManager.GET_DEVICES_OUTPUTS)
      .firstOrNull { it.id == deviceId }
  }

  private fun isDefaultOutputDevice(device: AudioDeviceInfo): Boolean {
    return when (device.type) {
      AudioDeviceInfo.TYPE_BUILTIN_SPEAKER,
      AudioDeviceInfo.TYPE_BUILTIN_EARPIECE -> true
      else -> false
    }
  }

  private fun normalizeOutputKind(type: Int): String {
    return when (type) {
      AudioDeviceInfo.TYPE_BUILTIN_SPEAKER -> "built_in_speaker"
      AudioDeviceInfo.TYPE_BUILTIN_EARPIECE -> "built_in_receiver"
      AudioDeviceInfo.TYPE_BUILTIN_SPEAKER_SAFE -> "built_in_speaker"
      AudioDeviceInfo.TYPE_WIRED_HEADSET -> "wired_headset"
      AudioDeviceInfo.TYPE_WIRED_HEADPHONES -> "wired_headphones"
      AudioDeviceInfo.TYPE_BLUETOOTH_A2DP,
      AudioDeviceInfo.TYPE_BLUETOOTH_SCO,
      AudioDeviceInfo.TYPE_BLE_HEADSET,
      AudioDeviceInfo.TYPE_BLE_SPEAKER,
      AudioDeviceInfo.TYPE_BLE_BROADCAST -> "bluetooth"
      AudioDeviceInfo.TYPE_USB_DEVICE,
      AudioDeviceInfo.TYPE_USB_ACCESSORY,
      AudioDeviceInfo.TYPE_USB_HEADSET -> "usb"
      AudioDeviceInfo.TYPE_HDMI,
      AudioDeviceInfo.TYPE_HDMI_ARC,
      AudioDeviceInfo.TYPE_HDMI_EARC -> "hdmi"
      AudioDeviceInfo.TYPE_LINE_ANALOG,
      AudioDeviceInfo.TYPE_LINE_DIGITAL -> "line"
      AudioDeviceInfo.TYPE_DOCK -> "dock"
      AudioDeviceInfo.TYPE_TELEPHONY -> "telephony"
      AudioDeviceInfo.TYPE_HEARING_AID -> "hearing_aid"
      AudioDeviceInfo.TYPE_REMOTE_SUBMIX -> "remote_submix"
      else -> "unknown"
    }
  }

  private fun rejectNotFound(playerId: String, promise: Promise) {
    promise.reject("PCM_PLAYER_NOT_FOUND", "PCM player not found: $playerId")
  }

  private fun rejectDestroyed(playerId: String, promise: Promise) {
    promise.reject("PCM_PLAYER_DESTROYED", "PCM player already destroyed: $playerId")
  }

  private fun rejectIfTerminalError(session: PcmPlayerSession, promise: Promise): Boolean {
    val error = session.terminalErrorSnapshot() ?: return false
    promise.reject(error.first, error.second, session.terminalErrorCause())
    return true
  }

  /** Frees a session's playback resources and its audio-session intent (every step is idempotent). */
  private fun releaseSession(session: PcmPlayerSession) {
    try {
      session.destroy()
    } catch (_: Exception) {
    }
    try {
      PaAudioSessionCoordinator.unregisterTrack(session.track)
    } catch (_: Exception) {
    }
    PaAudioSessionCoordinator.releaseIntent(session.intentId)
  }

  private companion object {
    const val TAG = "PcmPlayerService"
    /** An offline buffer released between the shared check and the player (the check's code). */
    const val BUFFER_NOT_FOUND = "PCM_PLAYER_BUFFER_NOT_FOUND"
    val nextIntentOrdinal = AtomicLong()

    /**
     * A live or an offline audio buffer, mono; a live one gets a pinned cursor at the start
     * position. Any state: a finished recording plays too.
     */
    val PCM_START =
      LiveStartSpec(
        StartCodesId.PcmPlayer,
        LiveBufferSpec(
          LiveBufKind.LIVE_AUDIO,
          LiveBufRole.IN,
          openCursor = true,
          pin = true,
          acceptOffline = true,
          channels = 1,
        ),
      )
  }
}
