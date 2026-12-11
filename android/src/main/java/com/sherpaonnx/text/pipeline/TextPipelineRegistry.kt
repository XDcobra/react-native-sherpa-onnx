package com.sherpaonnx.text.pipeline

import com.sherpaonnx.SherpaOnnxNativeLoader
import java.io.File
import java.util.concurrent.ConcurrentHashMap

/**
 * Facade over shared C++ TextRegistry.
 * Handle maps keep Kotlin listeners; text/spool SoT is in C++.
 */
object TextPipelineRegistry {
  init {
    SherpaOnnxNativeLoader.ensureLoaded()
  }

  private val offlineEntries = ConcurrentHashMap<String, OfflineTextEntry>()
  private val liveEntries = ConcurrentHashMap<String, LiveTextEntry>()

  @Volatile
  private var cacheDir: File? = null

  @Volatile
  var liveTextPartialEmitter: ((LiveTextEntry, String) -> Unit)? = null

  internal fun notifyLivePartialWritten(entry: LiveTextEntry, source: String) {
    liveTextPartialEmitter?.invoke(entry, source)
  }

  fun initializeWithCacheDir(dir: File) {
    cacheDir = dir
    TextBufferNative.nativeInit(dir.absolutePath)
  }

  fun createEmptyOffline(): OfflineTextEntry {
    val id =
      TextBufferNative.nativeCreateEmptyOffline()
        ?: throw IllegalStateException("Failed to create empty offline text buffer")
    val entry = OfflineTextEntry(bufferId = id)
    offlineEntries[id] = entry
    return entry
  }

  fun createOfflineFromText(
    text: String,
    lang: String = "",
    emotion: String = "",
    event: String = "",
  ): OfflineTextEntry {
    val id =
      TextBufferNative.nativeCreateOfflineFromText(text, lang, emotion, event)
        ?: throw IllegalStateException("Failed to create offline text buffer")
    val entry = OfflineTextEntry(bufferId = id)
    offlineEntries[id] = entry
    return entry
  }

  fun createOfflineFromLive(liveBufferId: String, mode: String = "fullIfSpooled"): OfflineTextEntry {
    val id =
      try {
        TextBufferNative.nativeCreateOfflineFromLive(liveBufferId, mode)
      } catch (e: IllegalStateException) {
        // The native core reports "TEXT_SPOOL_UNAVAILABLE: message" (same codes as iOS).
        throw nativeCodedException(e.message, "createOfflineFromLive failed for $liveBufferId mode=$mode")
      } ?: throw TextPipelineException(
        TextErrorCodes.INVALID_ARGUMENT,
        "createOfflineFromLive failed for $liveBufferId mode=$mode",
      )
    val entry = OfflineTextEntry.wrap(id) ?: OfflineTextEntry(bufferId = id)
    offlineEntries[id] = entry
    return entry
  }

  private val nativeCodedMessage = Regex("^(TEXT_[A-Z0-9_]+): (.*)$", RegexOption.DOT_MATCHES_ALL)

  /**
   * Splits a native "CODE: message" error. An uncoded one is a not-found, a rejected argument
   * (unknown mode) or any other native failure (TEXT_INTERNAL_ERROR).
   */
  private fun nativeCodedException(raw: String?, fallback: String): TextPipelineException {
    val text = raw?.takeIf { it.isNotBlank() } ?: fallback
    val coded = nativeCodedMessage.matchEntire(text)
    if (coded != null) {
      return TextPipelineException(coded.groupValues[1], coded.groupValues[2])
    }
    val code =
      when {
        text.startsWith("Live text buffer not found") -> TextErrorCodes.BUFFER_NOT_FOUND
        text.startsWith("Unknown mode") -> TextErrorCodes.INVALID_ARGUMENT
        else -> TextErrorCodes.INTERNAL_ERROR
      }
    return TextPipelineException(code, text)
  }

  private fun defaultSpoolPath(): String {
    val dir = cacheDir ?: File(System.getProperty("java.io.tmpdir") ?: ".")
    return File(dir, "txt_spool_${System.nanoTime()}.bin").absolutePath
  }

  fun createLive(
    windowMaxChars: Int = 65536,
    maxSegments: Int = 4096,
    emitPartialEvents: Boolean = false,
    partialEventMinIntervalMs: Long = 0,
    spoolingMode: TextSpoolingMode = TextSpoolingMode.ON,
    spoolingPath: String? = null,
    spoolingTemporary: Boolean? = null,
    spoolingThresholdBytes: Long = 0,
  ): LiveTextEntry {
    val resolvedSpoolPath =
      if (spoolingMode == TextSpoolingMode.OFF) null else (spoolingPath ?: defaultSpoolPath())
    val resolvedTemporary = spoolingTemporary ?: spoolingPath.isNullOrEmpty()
    val id =
      try {
        TextBufferNative.nativeCreateLive(
          windowMaxChars,
          maxSegments,
          emitPartialEvents,
          partialEventMinIntervalMs,
          spoolingMode.rawValue(),
          resolvedSpoolPath,
          resolvedTemporary,
          spoolingThresholdBytes,
        )
      } catch (e: IllegalStateException) {
        // The native core reports "TEXT_SPOOL_...: message" (same codes as iOS).
        throw nativeCodedException(e.message, "Failed to create live text buffer")
      } ?: throw IllegalStateException("Failed to create live text buffer")
    val entry =
      LiveTextEntry(
        bufferId = id,
        windowMaxChars = windowMaxChars,
        maxSegments = maxSegments,
        emitPartialEvents = emitPartialEvents,
        partialEventMinIntervalMs = partialEventMinIntervalMs,
        spoolingMode = spoolingMode,
        spoolPath = resolvedSpoolPath,
        spoolTemporary = resolvedTemporary,
        spoolThresholdBytes = spoolingThresholdBytes,
      )
    liveEntries[id] = entry
    return entry
  }

  fun createLiveFromOffline(offlineBufferId: String): LiveTextEntry {
    val spoolingMode = TextSpoolingMode.ON
    val resolvedSpoolPath = defaultSpoolPath()
    val id =
      try {
        TextBufferNative.nativeCreateLiveFromOffline(
          offlineBufferId,
          65536,
          4096,
          false,
          0L,
          spoolingMode.rawValue(),
          resolvedSpoolPath,
          true,
        )
      } catch (e: IllegalStateException) {
        // The native core reports "TEXT_BUFFER_NOT_FOUND: message" etc. (same codes as iOS).
        throw nativeCodedException(e.message, "createLiveFromOffline failed for $offlineBufferId")
      } ?: throw TextPipelineException(
        TextErrorCodes.INTERNAL_ERROR,
        "createLiveFromOffline failed for $offlineBufferId",
      )
    val entry =
      LiveTextEntry(
        bufferId = id,
        windowMaxChars = 65536,
        maxSegments = 4096,
        emitPartialEvents = false,
        partialEventMinIntervalMs = 0L,
        spoolingMode = spoolingMode,
        spoolPath = resolvedSpoolPath,
        spoolTemporary = true,
        spoolThresholdBytes = 0,
      )
    liveEntries[id] = entry
    return entry
  }

  fun getOffline(bufferId: String): OfflineTextEntry? {
    offlineEntries[bufferId]?.let { return it }
    val wrapped = OfflineTextEntry.wrap(bufferId) ?: return null
    offlineEntries[bufferId] = wrapped
    return wrapped
  }

  /**
   * The Kotlin handle of a live text buffer a pipeline start just acquired (`LiveStart`): the
   * cached entry, or a new one cached for it. No native lookup: the shared start check resolved
   * the id.
   */
  fun liveHandle(bufferId: String): LiveTextEntry =
    liveEntries[bufferId] ?: liveEntries.computeIfAbsent(bufferId) { LiveTextEntry(bufferId = it) }

  fun getLive(bufferId: String): LiveTextEntry? {
    liveEntries[bufferId]?.let { return it }
    val wrapped = LiveTextEntry.wrap(bufferId) ?: return null
    liveEntries[bufferId] = wrapped
    return wrapped
  }

  fun release(bufferId: String): Boolean {
    offlineEntries.remove(bufferId)
    liveEntries.remove(bufferId)?.let {
      try {
        it.release()
      } catch (_: Exception) {
      }
      return true
    }
    return TextBufferNative.nativeRelease(bufferId)
  }

  fun releaseAll() {
    for (id in liveEntries.keys.toList()) {
      release(id)
    }
    for (id in offlineEntries.keys.toList()) {
      release(id)
    }
    TextBufferNative // ensure class loaded
  }
}
