package com.sherpaonnx.audio.pipeline

import android.content.Context
import android.util.Log
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.WritableMap
import com.sherpaonnx.SherpaOnnxNativeLoader
import java.io.File
import java.util.concurrent.ConcurrentHashMap

private const val TAG = "PipelineAudioRegistry"

/**
 * Facade over shared C++ AudioRegistry.
 * Kotlin maps hold handles (listeners / type aliases) only — PCM SoT is in C++.
 */
object PipelineAudioRegistry {
  init {
    SherpaOnnxNativeLoader.ensureLoaded()
  }

  private val offlineEntries = ConcurrentHashMap<String, OfflineEntry>()
  private val liveEntries = ConcurrentHashMap<String, LiveEntry>()
  private val framesSinkInstalled = java.util.concurrent.atomic.AtomicBoolean(false)

  /** A framesAppended event C++ sent for an append no Kotlin LiveEntry made. */
  internal fun dispatchNativeFramesAppended(event: LiveFramesAppendedEvent) {
    liveEntries[event.liveBufferId]?.dispatchNativeFramesAppended(event)
  }

  @Volatile
  var cacheDir: File? = null

  fun initializeWithCacheDir(context: Context, dir: File) {
    cacheDir = dir
    val ram =
      try {
        val act = context.getSystemService(Context.ACTIVITY_SERVICE) as android.app.ActivityManager
        val info = android.app.ActivityManager.MemoryInfo()
        act.getMemoryInfo(info)
        info.totalMem
      } catch (_: Exception) {
        6L * 1024L * 1024L * 1024L
      }
    AudioBufferNative.nativeInit(dir.absolutePath, ram)
  }

  fun createOfflineFromFloatArray(
    samples: FloatArray,
    sampleRate: Int,
    channelCount: Int = 1,
  ): OfflineEntry {
    require(sampleRate > 0)
    require(samples.isNotEmpty())
    require(channelCount >= 1)
    require(samples.size % channelCount == 0) { "samples.size must be a multiple of channelCount" }
    val id =
      AudioBufferNative.nativeCreateOfflineFromSamples(samples, sampleRate, channelCount)
        ?: throw IllegalStateException("Failed to create offline buffer")
    val entry = OfflineEntry.wrap(id) ?: OfflineEntry.InMemory(id, sampleRate, channelCount)
    offlineEntries[id] = entry
    return entry
  }

  fun createOfflineFromMmapFile(
    f32FilePath: String,
    numSamples: Int,
    sampleRate: Int,
    channelCount: Int = 1,
  ): OfflineEntry {
    require(sampleRate > 0)
    require(numSamples > 0)
    val id =
      AudioBufferNative.nativeCreateOfflineFromF32File(f32FilePath, sampleRate, channelCount)
        ?: throw IllegalStateException("Failed to mmap offline f32")
    val entry = OfflineEntry.MmapBacked(id, sampleRate, channelCount, f32FilePath)
    offlineEntries[id] = entry
    return entry
  }

  fun createEmptyOffline(sampleRate: Int, channelCount: Int = 1): OfflineEntry {
    require(sampleRate > 0)
    require(channelCount == 1)
    val id =
      AudioBufferNative.nativeCreateEmptyOffline(sampleRate, channelCount)
        ?: throw IllegalStateException("Failed to create empty offline")
    val entry = OfflineEntry.InMemory(id, sampleRate, channelCount)
    offlineEntries[id] = entry
    return entry
  }

  fun replaceOfflineEntry(bufferId: String, entry: OfflineEntry) {
    if (entry.bufferId != bufferId) {
      AudioBufferNative.nativeRelease(bufferId)
      offlineEntries.remove(bufferId)
    }
    offlineEntries[entry.bufferId] = entry
  }

  fun createOfflineFromLive(
    liveBufferId: String,
    mode: String = "fullIfSpooled",
    targetSampleRateHz: Int? = null,
  ): OfflineEntry {
    if (mode != "fullIfSpooled" && mode != "windowSnapshot") {
      throw IllegalArgumentException(
        "Unknown mode: $mode. Use 'fullIfSpooled' or 'windowSnapshot'."
      )
    }
    val live =
      getLive(liveBufferId)
        ?: if (isInvalidatedLiveBuffer(liveBufferId)) {
          throw BufferInvalidatedException(
            "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid",
          )
        } else {
          throw PipelineAudioException(
            PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
            "Live buffer not found: $liveBufferId",
          )
        }

    val effectiveTarget = resolveEffectiveTargetSampleRateHz(targetSampleRateHz, live.sampleRate)
    if (mode == "fullIfSpooled") {
      // Moves the recording: the shared C++ move reads it in place, resamples into the new
      // buffer and only then invalidates the live id, so a failure keeps the live buffer.
      val result =
        AudioBufferNative.nativeMoveLiveToOffline(liveBufferId, effectiveTarget)
          ?: throw PipelineAudioException(
            PipelineAudioErrorCodes.INTERNAL_ERROR,
            "Failed to create offline buffer from live",
          )
      val id = result.getOrNull(0).orEmpty()
      if (id.isEmpty()) {
        val code = result.getOrNull(1)?.takeIf { it.isNotEmpty() } ?: PipelineAudioErrorCodes.INTERNAL_ERROR
        val message = result.getOrNull(2)?.takeIf { it.isNotEmpty() } ?: "Failed to create offline buffer from live"
        if (code == PipelineAudioErrorCodes.BUFFER_INVALIDATED) throw BufferInvalidatedException(message)
        throw PipelineAudioException(code, message)
      }
      liveEntries.remove(liveBufferId)
      // The move is committed (the live id is gone). A handle that cannot be built must not
      // leave the new buffer behind unreported: free it and say what happened.
      val moved =
        OfflineEntry.wrap(id)
          ?: run {
            AudioBufferNative.nativeRelease(id)
            throw PipelineAudioException(
              PipelineAudioErrorCodes.INTERNAL_ERROR,
              "The live buffer $liveBufferId was moved but its offline buffer $id could not be opened; it was released",
            )
          }
      offlineEntries[id] = moved
      return moved
    }

    // windowSnapshot: copy the ring without invalidating the live buffer. An empty ring
    // gives an empty buffer (at the new rate), like the move and iOS.
    val ring = live.snapshotRing()
    if (ring.isEmpty()) return createEmptyOffline(effectiveTarget, live.channelCount)
    val entry = createOfflineFromFloatArray(ring, live.sampleRate, live.channelCount)
    offlineEntries[entry.bufferId] = entry
    if (effectiveTarget == entry.sampleRate) return entry
    // The full-rate copy is only an intermediate: release it once resampled.
    try {
      return createOfflineFromRange(entry.bufferId, 0L, -1L, effectiveTarget)
    } finally {
      release(entry.bufferId)
    }
  }

  fun transferOfflineFromLive(
    liveBufferId: String,
    mode: String = "fullIfSpooled",
  ): OfflineEntry {
    if (mode != "fullIfSpooled") {
      throw TransferException(
        PipelineAudioErrorCodes.INVALID_ARGUMENT,
        "Unsupported transfer mode: $mode. Use 'fullIfSpooled'.",
      )
    }
    if (getLive(liveBufferId) == null) {
      if (isInvalidatedLiveBuffer(liveBufferId)) {
        throw TransferException(
          PipelineAudioErrorCodes.BUFFER_INVALIDATED,
          "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid",
        )
      }
      throw TransferException(
        PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
        "Live buffer not found: $liveBufferId",
      )
    }
    return try {
      createOfflineFromLive(liveBufferId, mode, null)
    } catch (e: BufferInvalidatedException) {
      throw TransferException(PipelineAudioErrorCodes.BUFFER_INVALIDATED, e.message ?: "")
    } catch (e: IllegalArgumentException) {
      throw TransferException(PipelineAudioErrorCodes.INVALID_ARGUMENT, e.message ?: "")
    } catch (e: IllegalStateException) {
      throw TransferException(PipelineAudioErrorCodes.INVALID_STATE, e.message ?: "")
    } catch (e: PipelineAudioException) {
      throw TransferException(e.code, e.message ?: "")
    }
  }

  /**
   * New offline buffer from `[fromUs, toUs)` (µs) of an offline buffer
   * (null: buffer start / end) at `targetSampleRateHz` (null/0: source rate).
   * Resampling is band-limited (libswresample) when FFmpeg is linked.
   */
  fun createOfflineFromOffline(
    sourceBufferId: String,
    targetSampleRateHz: Int? = null,
    fromUs: Double? = null,
    toUs: Double? = null,
  ): OfflineEntry {
    val source =
      getOffline(sourceBufferId)
        ?: throw IllegalArgumentException("Offline buffer not found: $sourceBufferId")
    val effectiveTarget = resolveEffectiveTargetSampleRateHz(targetSampleRateHz, source.sampleRate)
    val startFrame =
      fromUs?.let { kotlin.math.round(it * source.sampleRate / 1_000_000.0).toLong() } ?: 0L
    val endFrame =
      toUs?.let { kotlin.math.round(it * source.sampleRate / 1_000_000.0).toLong() } ?: -1L
    val fullRange = startFrame <= 0L && endFrame < 0L
    if (!fullRange || effectiveTarget != source.sampleRate) {
      if (effectiveTarget != source.sampleRate && source.channelCount != 1) {
        throw IllegalArgumentException(
          "Resampling offline→offline requires mono (channelCount=1), got ${source.channelCount}",
        )
      }
      return createOfflineFromRange(source.bufferId, startFrame, endFrame, effectiveTarget)
    }
    // Same rate, whole buffer: one C-side copy via floatPtr (not readAllSamples + recreate).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
    val cloned =
      AudioBufferNative.nativeCloneOffline(source.bufferId)
        ?: throw PipelineAudioException(
          PipelineAudioErrorCodes.INTERNAL_ERROR,
          "Failed to clone offline buffer",
        )
    val clonedId = cloned.getOrNull(0).orEmpty()
    if (clonedId.isEmpty()) {
      throw PipelineAudioException(
        cloned.getOrNull(1)?.takeIf { it.isNotEmpty() } ?: PipelineAudioErrorCodes.INTERNAL_ERROR,
        cloned.getOrNull(2)?.takeIf { it.isNotEmpty() } ?: "Failed to clone offline buffer",
      )
    }
    val wrapped =
      OfflineEntry.wrap(clonedId)
        ?: throw IllegalStateException("Cloned offline handle missing: $clonedId")
    offlineEntries[clonedId] = wrapped
    return wrapped
  }

  /**
   * New offline buffer with `mix - gain * part`, sample by sample (shared C++ registry).
   * @throws PipelineAudioException with the native error code.
   */
  fun createOfflineFromDifference(
    mixBufferId: String,
    partBufferId: String,
    gain: Float = 1.0f,
  ): OfflineEntry {
    val result =
      AudioBufferNative.nativeCreateOfflineFromDifference(mixBufferId, partBufferId, gain)
        ?: throw PipelineAudioException(
          PipelineAudioErrorCodes.INTERNAL_ERROR,
          "Failed to create offline buffer from difference",
        )
    val id = result.getOrNull(0).orEmpty()
    if (id.isEmpty()) {
      throw PipelineAudioException(
        result.getOrNull(1)?.takeIf { it.isNotEmpty() } ?: PipelineAudioErrorCodes.INTERNAL_ERROR,
        result.getOrNull(2)?.takeIf { it.isNotEmpty() }
          ?: "Failed to create offline buffer from difference",
      )
    }
    val wrapped =
      OfflineEntry.wrap(id)
        ?: throw PipelineAudioException(
          PipelineAudioErrorCodes.INTERNAL_ERROR,
          "Difference offline handle missing: $id",
        )
    offlineEntries[id] = wrapped
    return wrapped
  }

  private fun resolveEffectiveTargetSampleRateHz(target: Int?, sourceRate: Int): Int {
    // null / 0 keep the source rate; a negative rate is an error (same as iOS).
    require(target == null || target >= 0) { "targetSampleRateHz must be >= 0" }
    if (target == null || target == 0) return sourceRate
    return target
  }

  /** Shared C++ range copy / resample (reads the source in place). */
  private fun createOfflineFromRange(
    sourceBufferId: String,
    startFrame: Long,
    endFrame: Long,
    targetRate: Int,
  ): OfflineEntry {
    val r =
      AudioBufferNative.nativeCreateOfflineFromOfflineRange(
        sourceBufferId,
        startFrame,
        endFrame,
        targetRate,
      )
    val id = r.getOrNull(0)
    if (id.isNullOrEmpty()) {
      val code = r.getOrNull(1).orEmpty()
      val message = r.getOrNull(2).orEmpty()
      when (code) {
        PipelineAudioErrorCodes.BUFFER_NOT_FOUND ->
          throw IllegalArgumentException("Offline buffer not found: $sourceBufferId")
        PipelineAudioErrorCodes.INVALID_ARGUMENT -> throw IllegalArgumentException(message)
        else -> throw IllegalStateException(message.ifEmpty { "offline range copy failed" })
      }
    }
    val entry =
      OfflineEntry.wrap(id) ?: throw IllegalStateException("Offline handle missing: $id")
    offlineEntries[id] = entry
    return entry
  }

  fun populateOfflineIfEmpty(targetBufferId: String, sourceBufferId: String) {
    getOffline(sourceBufferId) ?: throw IllegalArgumentException("source not found")
    getOffline(targetBufferId) ?: throw IllegalArgumentException("target not found")
    val ok =
      AudioBufferNative.nativePopulateOfflineIfEmpty(targetBufferId, sourceBufferId)
    if (!ok) throw IllegalStateException("populate failed")
    // C moves source SoT into target and erases source id — mirror handle map.
    offlineEntries.remove(sourceBufferId)
    OfflineEntry.wrap(targetBufferId)?.let { offlineEntries[targetBufferId] = it }
  }

  fun upgradeToMmapIfNeeded(bufferId: String) {
    AudioBufferNative.nativeUpgradeToMmap(bufferId)
    val existing = offlineEntries[bufferId]
    if (existing is OfflineEntry.InMemory) {
      val path = AudioBufferNative.nativeOfflineFilePath(bufferId) ?: ""
      offlineEntries[bufferId] =
        OfflineEntry.MmapBacked(bufferId, existing.sampleRate, existing.channelCount, path)
    }
  }

  fun createLive(
    sampleRate: Int,
    channelCount: Int = 1,
    windowSeconds: Double = 60.0,
    persistence: PersistenceConfig? = null,
    appendEventConfig: LiveAppendEventConfig = LiveAppendEventConfig(),
    onFramesAppended: ((LiveFramesAppendedEvent) -> Unit)? = null,
    isTemporarySpool: Boolean = false,
  ): LiveEntry {
    require(sampleRate > 0) { "sampleRate must be > 0" }
    require(channelCount == 1) { "Only mono (channelCount=1) is supported" }
    require(windowSeconds > 0) { "windowSeconds must be > 0" }

    if (framesSinkInstalled.compareAndSet(false, true)) {
      AudioBufferNative.nativeInstallFramesAppendedSink()
    }
    val spoolPath = persistence?.filePath
    // A cap only for the modes that have one; the C++ entry enforces it.
    val spoolMaxSeconds =
      if (persistence?.retentionMode == RetentionMode.MAX_SECONDS) persistence.retentionSeconds else 0.0
    require(spoolMaxSeconds == 0.0 || (spoolMaxSeconds.isFinite() && spoolMaxSeconds > 0.0)) {
      "retention maxMs must be a finite number > 0"
    }
    val id =
      AudioBufferNative.nativeCreateLive(
        sampleRate,
        channelCount,
        windowSeconds,
        spoolPath,
        spoolPath != null && isTemporarySpool,
        spoolMaxSeconds,
        appendEventConfig.enabled,
        appendEventConfig.minIntervalMs,
      ) ?: throw (
        if (spoolPath != null) {
          // Past the checks above the native create refuses only a spool it cannot set up: the
          // file cannot be opened or its header written (bad path, full disk, no permission).
          PipelineAudioException(
            PipelineAudioErrorCodes.SPOOL_UNAVAILABLE,
            "Cannot open the live spool file: $spoolPath",
          )
        } else {
          IllegalStateException("Failed to create live buffer")
        }
      )

    val entry =
      LiveEntry(
        bufferId = id,
        sampleRate = sampleRate,
        channelCount = channelCount,
        windowSeconds = windowSeconds,
        persistence = persistence,
        appendEventConfig = appendEventConfig,
        onFramesAppended = onFramesAppended,
        isTemporarySpool = isTemporarySpool,
      )
    liveEntries[id] = entry
    return entry
  }

  fun appendSamplesToLive(
    liveBufferId: String,
    samples: FloatArray,
    sampleRate: Int,
    origin: LiveAppendOrigin = LiveAppendOrigin.Ingress(LiveAudioIngressSource.APPEND),
  ) {
    val entry = requireLiveEntry(liveBufferId)
    if (entry.state != LiveEntry.State.RECORDING) {
      throw IllegalStateException("Live buffer is finalized, cannot append")
    }
    entry.appendSamples(samples, sampleRate, origin)
  }

  fun appendOfflineToLive(liveBufferId: String, offlineBufferId: String) {
    val live = requireLiveEntry(liveBufferId)
    if (live.state != LiveEntry.State.RECORDING) {
      throw IllegalStateException("Live buffer is finalized, cannot append")
    }
    getOffline(offlineBufferId)
      ?: throw PipelineAudioException(
        PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
        "Offline buffer not found: $offlineBufferId",
      )
    // One JNI call; C chunks from floatPtr (no per-chunk FloatArray / Critical).
    // Perf keep: docs/internal/audiobuffer/performance/audiobuffer-perf-plan.md (C #16).
    if (!AudioBufferNative.nativeAppendOfflineToLive(liveBufferId, offlineBufferId)) {
      throw IllegalStateException("Failed to append offline to live")
    }
  }

  fun setLiveFramesAppendedListener(
    liveBufferId: String,
    listener: ((LiveFramesAppendedEvent) -> Unit)?,
  ) {
    requireLiveEntry(liveBufferId).setOnFramesAppendedListener(listener)
  }

  fun finalizeLive(liveBufferId: String) {
    requireLiveEntry(liveBufferId).finalize_()
  }

  fun getInfo(bufferId: String): WritableMap {
    getOffline(bufferId)?.let {
      return it.toWritableMap()
    }
    getLive(bufferId)?.let {
      return it.toWritableMap()
    }
    // A live id that was moved into an offline buffer stays reported as invalidated, also
    // after the moved id was released (the native record outlives the release).
    if (isInvalidatedLiveBuffer(bufferId)) {
      throw IllegalStateException("Live audio buffer $bufferId was moved into an offline buffer and is no longer valid")
    }
    throw IllegalArgumentException("AUDIO_BUFFER_NOT_FOUND: $bufferId")
  }

  fun release(bufferId: String): Boolean {
    offlineEntries.remove(bufferId)
    liveEntries.remove(bufferId)
    return AudioBufferNative.nativeRelease(bufferId)
  }

  /** Re-reads rate / channels / storage from the native entry (after a relabelling adopt). */
  fun refreshOffline(bufferId: String) {
    OfflineEntry.wrap(bufferId)?.let { offlineEntries[bufferId] = it }
  }

  fun getOffline(bufferId: String): OfflineEntry? {
    offlineEntries[bufferId]?.let { return it }
    val wrapped = OfflineEntry.wrap(bufferId) ?: return null
    offlineEntries[bufferId] = wrapped
    return wrapped
  }

  fun getLive(bufferId: String): LiveEntry? {
    liveEntries[bufferId]?.let { return it }
    val wrapped = LiveEntry.wrap(bufferId) ?: return null
    liveEntries[bufferId] = wrapped
    return wrapped
  }

  /**
   * The Kotlin handle of a live buffer a pipeline start just acquired (`LiveStart`): the cached
   * entry, or a new one cached for it, so the worker shares the append listeners of every other
   * user of the id. No native lookup: the shared start check resolved the id and gave
   * [sampleRate].
   */
  fun liveHandle(bufferId: String, sampleRate: Int): LiveEntry =
    liveEntries[bufferId] ?: liveEntries.computeIfAbsent(bufferId) { LiveEntry(it, sampleRate, 1) }

  fun isInvalidatedLiveBuffer(bufferId: String): Boolean =
    AudioBufferNative.nativeIsInvalidatedLive(bufferId)

  /**
   * Rejects [promise] for a live buffer id that failed to resolve: `AUDIO_BUFFER_INVALIDATED` when the
   * id was moved into an offline buffer, [notFoundCode] otherwise.
   */
  fun rejectMissingBuffer(
    promise: Promise,
    bufferId: String,
    label: String,
    notFoundCode: String,
  ) {
    val failure =
      LiveLookupFailure.resolve(isInvalidatedLiveBuffer(bufferId), bufferId, label, notFoundCode)
    promise.reject(failure.code, failure.message)
  }

  fun isOffline(bufferId: String): Boolean = AudioBufferNative.nativeIsOffline(bufferId)

  fun isLive(bufferId: String): Boolean = AudioBufferNative.nativeIsLive(bufferId)

  fun getLiveSamplesSlice(liveBufferId: String, startFrame: Int, frameCount: Int): FloatArray =
    AudioBufferNative.nativeReadLiveSlice(liveBufferId, startFrame, frameCount) ?: FloatArray(0)

  fun peekLiveCursor(liveBufferId: String, cursorId: Int, maxSamples: Int): FloatArray =
    AudioBufferNative.nativePeekCursor(liveBufferId, cursorId, maxSamples) ?: FloatArray(0)

  fun drainLiveCursor(liveBufferId: String, cursorId: Int, maxSamples: Int): FloatArray =
    AudioBufferNative.nativeDrainCursor(liveBufferId, cursorId, maxSamples) ?: FloatArray(0)

  fun releaseLiveCursor(liveBufferId: String, cursorId: Int) {
    AudioBufferNative.nativeReleaseCursor(liveBufferId, cursorId)
  }

  fun clear() {
    for (id in offlineEntries.keys.toList()) {
      release(id)
    }
    for (id in liveEntries.keys.toList()) {
      release(id)
    }
  }

  private fun requireLiveEntry(liveBufferId: String): LiveEntry =
    getLive(liveBufferId)
      ?: if (isInvalidatedLiveBuffer(liveBufferId)) {
        throw PipelineAudioException(
          PipelineAudioErrorCodes.BUFFER_INVALIDATED,
          "Live audio buffer $liveBufferId was moved into an offline buffer and is no longer valid",
        )
      } else {
        throw PipelineAudioException(
          PipelineAudioErrorCodes.BUFFER_NOT_FOUND,
          "Live buffer not found: $liveBufferId",
        )
      }
}

class TransferException(
  val code: String,
  message: String,
) : RuntimeException(message)

/** Pipeline audio failure carrying one of [PipelineAudioErrorCodes]. */
class PipelineAudioException(
  val code: String,
  message: String,
) : RuntimeException(message)

class BufferInvalidatedException(
  message: String,
) : RuntimeException(message)
