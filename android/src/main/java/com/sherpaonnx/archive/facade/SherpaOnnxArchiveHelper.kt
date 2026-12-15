package com.sherpaonnx.archive.facade

import android.content.Context
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.sherpaonnx.archive.core.ExtractionSubmission
import com.sherpaonnx.archive.core.SherpaOnnxExtractionNotificationHelper
import com.sherpaonnx.errors.NativeCodedException
import java.util.concurrent.ExecutorService
import java.util.concurrent.Executors

/**
 * Archive extraction helper using native libarchive.
 * Supports resumable extraction via skipEntries and per-operation cancellation.
 */
class SherpaOnnxArchiveHelper {
  companion object {
    /** Thread pool for extractions - allows up to 2 concurrent extractions. */
    private val extractExecutor: ExecutorService = Executors.newFixedThreadPool(2)

    /** Deletes run off the module thread and never wait behind a long extraction. */
    private val removeExecutor: ExecutorService = Executors.newCachedThreadPool()

    init {
      try {
        System.loadLibrary("sherpaonnx")
      } catch (e: UnsatisfiedLinkError) {
        throw RuntimeException("Failed to load sherpaonnx library: ${e.message}")
      }
    }
  }

  /**
   * Extract an archive (tar.bz2/tar.zst - auto-detected) to target directory.
   * Runs on background thread. Promise resolves with result map containing:
   * success, paused, lastEntryIndex, lastEntryPath, bytesExtracted, path, sha256, reason.
   */
  fun extract(
    sourcePath: String,
    targetPath: String,
    force: Boolean,
    skipEntries: Int,
    operationId: String,
    promise: Promise,
    onProgress: (bytes: Long, totalBytes: Long, percent: Double, entryIndex: Int) -> Unit,
    extractionNotification: SherpaOnnxExtractionNotificationHelper? = null,
    skipIntegrityProbe: Boolean = false,
  ) {
    // Registered here, before the work is queued: a cancel that arrives while the extraction
    // waits for a worker is then honoured (the native extraction returns paused).
    nativeBeginOperation(operationId)
    submitExtraction(operationId, promise) {
      val notif = extractionNotification
      var started = false
      try {
        notif?.start()
        val wrappedCallback = object : Any() {
          fun invoke(bytesExtracted: Long, totalBytes: Long, percent: Double, entryIndex: Int) {
            onProgress(bytesExtracted, totalBytes, percent, entryIndex)
            notif?.updateProgress(percent)
          }
        }
        started = true
        nativeExtract(
          sourcePath,
          targetPath,
          force,
          skipEntries,
          operationId,
          wrappedCallback,
          skipIntegrityProbe,
          promise,
        )
      } catch (e: Exception) {
        if (!started) nativeEndOperation(operationId)
        val result = Arguments.createMap()
        result.putBoolean("success", false)
        result.putBoolean("paused", false)
        result.putInt("lastEntryIndex", -1)
        result.putDouble("bytesExtracted", 0.0)
        result.putString("lastEntryPath", "")
        result.putString("reason", "Archive extraction error: ${e.message}")
        promise.resolve(result)
      } finally {
        notif?.finish()
      }
    }
  }

  /**
   * Extract from Android APK asset stream. Auto-detects compression format.
   */
  fun extractFromAsset(
    context: Context,
    assetPath: String,
    targetPath: String,
    force: Boolean,
    skipEntries: Int,
    operationId: String,
    promise: Promise,
    onProgress: (bytes: Long, totalBytes: Long, percent: Double, entryIndex: Int) -> Unit,
    extractionNotification: SherpaOnnxExtractionNotificationHelper? = null,
  ) {
    nativeBeginOperation(operationId)
    submitExtraction(operationId, promise) {
      val notif = extractionNotification
      var started = false
      try {
        notif?.start()
        val progressCallback = object : Any() {
          fun invoke(bytesExtracted: Long, totalBytes: Long, percent: Double, entryIndex: Int) {
            onProgress(bytesExtracted, totalBytes, percent, entryIndex)
            notif?.updateProgress(percent)
          }
        }
        context.assets.open(assetPath).use { stream ->
          started = true
          nativeExtractFromStream(stream, targetPath, force, skipEntries, operationId, progressCallback, promise)
        }
      } catch (e: Exception) {
        if (!started) nativeEndOperation(operationId)
        val result = Arguments.createMap()
        result.putBoolean("success", false)
        result.putBoolean("paused", false)
        result.putInt("lastEntryIndex", -1)
        result.putDouble("bytesExtracted", 0.0)
        result.putString("lastEntryPath", "")
        result.putString("reason", e.message ?: "Failed to open asset")
        promise.resolve(result)
      } finally {
        notif?.finish()
      }
    }
  }

  /**
   * Queues an extraction whose operation id was registered with nativeBeginOperation. When the queue
   * refuses the task (the executor is shut down or saturated) nothing will ever run it: the
   * registration is dropped here and the promise resolves with a failed result, so the id does not
   * stay registered for good.
   */
  private fun submitExtraction(operationId: String, promise: Promise, task: () -> Unit) {
    ExtractionSubmission.submit(
      executor = extractExecutor,
      operationId = operationId,
      endOperation = { id -> nativeEndOperation(id) },
      onRejected = { e ->
        val result = Arguments.createMap()
        result.putBoolean("success", false)
        result.putBoolean("paused", false)
        result.putInt("lastEntryIndex", -1)
        result.putDouble("bytesExtracted", 0.0)
        result.putString("lastEntryPath", "")
        result.putString("reason", "Archive extraction could not be started: ${e.message}")
        promise.resolve(result)
      },
      task = task,
    )
  }

  /** Cancel an ongoing extraction by operation ID. */
  fun cancelOperation(operationId: String) {
    nativeCancelOperation(operationId)
  }

  /**
   * Removes a file, a symbolic link or a directory tree without following any link (shared C++
   * RemoveTreeNoFollow). Resolves null, also when nothing was there; rejects with FILEIO_* codes.
   */
  fun removeFileTree(path: String, promise: Promise) {
    removeExecutor.execute {
      try {
        nativeRemoveFileTree(path)
        promise.resolve(null)
      } catch (e: NativeCodedException) {
        promise.reject(e.code, e.message, e)
      } catch (e: Exception) {
        promise.reject("FILEIO_WRITE_FAILED", e.message ?: "Failed to remove $path", e)
      }
    }
  }

  fun computeFileSha256(filePath: String, promise: Promise) {
    nativeComputeFileSha256(filePath, promise)
  }

  /**
   * Probe archive integrity (stat + libarchive open + first header).
   * [expectedBytes] null or <= 0 skips the size completeness check.
   */
  fun probeArchive(sourcePath: String, expectedBytes: Double?, promise: Promise) {
    val expected = expectedBytes ?: -1.0
    nativeProbeArchive(sourcePath, expected, promise)
  }

  // Native JNI methods

  private external fun nativeExtract(
    sourcePath: String,
    targetPath: String,
    force: Boolean,
    skipEntries: Int,
    operationId: String,
    progressCallback: Any?,
    skipIntegrityProbe: Boolean,
    promise: Promise
  )

  private external fun nativeExtractFromStream(
    inputStream: java.io.InputStream,
    targetPath: String,
    force: Boolean,
    skipEntries: Int,
    operationId: String,
    progressCallback: Any?,
    promise: Promise
  )

  private external fun nativeBeginOperation(operationId: String)

  private external fun nativeEndOperation(operationId: String)

  private external fun nativeCancelOperation(operationId: String)

  private external fun nativeRemoveFileTree(path: String)

  private external fun nativeComputeFileSha256(
    filePath: String,
    promise: Promise
  )

  private external fun nativeProbeArchive(
    sourcePath: String,
    expectedBytes: Double,
    promise: Promise
  )
}