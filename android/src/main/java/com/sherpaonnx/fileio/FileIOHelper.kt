package com.sherpaonnx.fileio

import android.content.ClipData
import android.content.Intent
import android.net.Uri
import android.util.Log
import androidx.core.content.FileProvider
import com.facebook.react.bridge.Arguments
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableArray
import com.facebook.react.bridge.ReadableMap
import com.facebook.react.bridge.WritableMap
import com.facebook.react.modules.core.DeviceEventManagerModule
import com.sherpaonnx.cancel.NativeCancel
import java.io.File
import java.io.FileInputStream
import java.io.OutputStream

/**
 * Android file I/O helper implementing copyFile, saveText, shareFiles, cancelFileIO.
 * Delegates resolution to [FileIOResolver] and streaming to [FileIOStreamCopy].
 */
internal class FileIOHelper(private val context: ReactApplicationContext) {

  private val logTag = "SherpaOnnxFileIO"
  private val resolver = FileIOResolver(context)

  fun configureNoFdCache(maxBytes: Long?, maxAgeMs: Long?) {
    resolver.configureNoFdCache(maxBytes, maxAgeMs)
  }

  fun isNofdCachePath(path: String): Boolean = resolver.isNofdCachePath(path)

  /**
   * Copies the source; blocks until it is done, so call it from a background thread. The caller
   * registers the operation ([cancelLease], taken on the calling thread before the work is queued,
   * so `cancelFileIO` reaches it); this call closes the lease.
   */
  fun copyFile(
    source: ReadableMap,
    destination: ReadableMap,
    overwrite: Boolean,
    createParentDirectories: Boolean,
    operationId: String,
    cancelLease: NativeCancel.Lease,
    promise: Promise,
  ) {
    try {
      val readHandle = resolver.resolveSource(source)
      val writeHandle = resolver.resolveDestination(
        destination = destination,
        overwrite = overwrite,
        createParentDirectories = createParentDirectories,
      )

      readHandle.use { rh ->
        writeHandle.use { wh ->
          fun copyFromReadHandleToOutput(output: OutputStream): Long {
            return when (rh) {
              is FileIOResolver.ReadHandle.FilePath -> {
                val totalBytes = rh.file.length()
                FileInputStream(rh.file).use { input ->
                  FileIOStreamCopy.copy(
                    input,
                    output,
                    totalBytes,
                    cancelLease,
                  ) { transferred, total, percent ->
                    emitProgress(operationId, transferred, total, percent)
                  }
                }
              }
              is FileIOResolver.ReadHandle.FileDescriptor -> {
                val totalBytes = rh.length ?: 0L
                FileInputStream(rh.pfd.fileDescriptor).use { input ->
                  FileIOStreamCopy.copy(
                    input,
                    output,
                    totalBytes,
                    cancelLease,
                  ) { transferred, total, percent ->
                    emitProgress(operationId, transferred, total, percent)
                  }
                }
              }
              is FileIOResolver.ReadHandle.Stream -> {
                val totalBytes = rh.length ?: 0L
                FileIOStreamCopy.copy(
                  rh.inputStream,
                  output,
                  totalBytes,
                  cancelLease,
                ) { transferred, total, percent ->
                  emitProgress(operationId, transferred, total, percent)
                }
              }
            }
          }

          val bytesCopied: Long
          val outputKind: String
          val outputPath: String

          when (wh) {
            is FileIOResolver.WriteHandle.FilePath -> {
              outputKind = "fs"
              outputPath = wh.file.absolutePath
              wh.prepareForOverwrite()
              wh.file.outputStream().use { output ->
                bytesCopied = copyFromReadHandleToOutput(output)
              }
            }
            is FileIOResolver.WriteHandle.Stream -> {
              outputKind = "contentUri"
              outputPath = wh.resultUri.toString()
              bytesCopied = copyFromReadHandleToOutput(wh.outputStream)
            }
          }

          val result = Arguments.createMap().apply {
            putDouble("bytesCopied", bytesCopied.toDouble())
            putString("outputKind", outputKind)
            putString("outputPath", outputPath)
          }
          promise.resolve(result)
        }
      }
    } catch (e: FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(logTag, "copyFile error", e)
      promise.reject(FileIOErrorCodes.READ_FAILED, e.message, e)
    } finally {
      cancelLease.close()
    }
  }

  /**
   * Read a whole source as UTF-8 text. Strict decoding: invalid UTF-8 rejects with
   * READ_FAILED instead of returning replacement characters. A leading BOM is dropped.
   * Call from a background thread.
   */
  fun readText(source: ReadableMap, encoding: String, promise: Promise) {
    try {
      if (!encoding.equals("utf8", ignoreCase = true) && !encoding.equals("utf-8", ignoreCase = true)) {
        throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Unsupported text encoding: $encoding")
      }
      val bytes = resolver.resolveSource(source).use { rh ->
        when (rh) {
          is FileIOResolver.ReadHandle.FilePath -> rh.file.readBytes()
          is FileIOResolver.ReadHandle.FileDescriptor ->
            FileInputStream(rh.pfd.fileDescriptor).use { it.readBytes() }
          is FileIOResolver.ReadHandle.Stream -> rh.inputStream.readBytes()
        }
      }
      val text = try {
        Charsets.UTF_8.newDecoder()
          .onMalformedInput(java.nio.charset.CodingErrorAction.REPORT)
          .onUnmappableCharacter(java.nio.charset.CodingErrorAction.REPORT)
          .decode(java.nio.ByteBuffer.wrap(bytes))
          .toString()
      } catch (e: java.nio.charset.CharacterCodingException) {
        throw FileIOException(FileIOErrorCodes.READ_FAILED, "File is not valid UTF-8 text")
      }
      promise.resolve(if (text.startsWith("\uFEFF")) text.substring(1) else text)
    } catch (e: FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(logTag, "readText error", e)
      promise.reject(FileIOErrorCodes.READ_FAILED, e.message, e)
    } catch (e: OutOfMemoryError) {
      promise.reject(FileIOErrorCodes.READ_FAILED, "File is too large to read as text", e)
    }
  }

  fun saveText(
    text: String,
    destination: ReadableMap,
    encoding: String,
    overwrite: Boolean,
    promise: Promise,
  ) {
    try {
      val writeHandle = resolver.resolveDestination(
        destination = destination,
        overwrite = overwrite,
        createParentDirectories = true,
      )
      writeHandle.use { wh ->
        val outputKind: String
        val outputPath: String
        val bytes = text.toByteArray(Charsets.UTF_8)

        when (wh) {
          is FileIOResolver.WriteHandle.FilePath -> {
            outputKind = "fs"
            outputPath = wh.file.absolutePath
            wh.prepareForOverwrite()
            wh.file.writeBytes(bytes)
          }
          is FileIOResolver.WriteHandle.Stream -> {
            outputKind = "contentUri"
            outputPath = wh.resultUri.toString()
            wh.outputStream.write(bytes)
            wh.outputStream.flush()
          }
        }

        val result = Arguments.createMap().apply {
          putString("outputKind", outputKind)
          putString("outputPath", outputPath)
        }
        promise.resolve(result)
      }
    } catch (e: FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(logTag, "saveText error", e)
      promise.reject(FileIOErrorCodes.WRITE_FAILED, e.message, e)
    }
  }

  /** Write raw bytes to a FileDestination (same resolve rules as [saveText]). */
  fun saveBytes(
    bytes: ByteArray,
    destination: ReadableMap,
    overwrite: Boolean,
    createParentDirectories: Boolean = false,
  ): WritableMap {
    val writeHandle = resolver.resolveDestination(
      destination = destination,
      overwrite = overwrite,
      createParentDirectories = createParentDirectories,
    )
    return writeHandle.use { wh ->
      val outputKind: String
      val outputPath: String
      when (wh) {
        is FileIOResolver.WriteHandle.FilePath -> {
          outputKind = "fs"
          outputPath = wh.file.absolutePath
          wh.prepareForOverwrite()
          wh.file.writeBytes(bytes)
        }
        is FileIOResolver.WriteHandle.Stream -> {
          outputKind = "contentUri"
          outputPath = wh.resultUri.toString()
          wh.outputStream.write(bytes)
          wh.outputStream.flush()
        }
      }
      Arguments.createMap().apply {
        putString("outputKind", outputKind)
        putString("outputPath", outputPath)
      }
    }
  }

  /** Read an entire FileSource into memory. */
  fun readAllBytes(source: ReadableMap): ByteArray {
    val readHandle = resolver.resolveSource(source)
    return try {
      when (readHandle) {
        is FileIOResolver.ReadHandle.FilePath -> {
          readHandle.file.readBytes()
        }
        is FileIOResolver.ReadHandle.FileDescriptor -> {
          FileInputStream(readHandle.pfd.fileDescriptor).use { it.readBytes() }
        }
        is FileIOResolver.ReadHandle.Stream -> {
          readHandle.inputStream.readBytes()
        }
      }
    } finally {
      readHandle.close()
    }
  }

  /** A content URI another app can read for [source] (FileProvider or the source's own URI). */
  private fun uriForShare(source: ReadableMap): Uri {
    val readHandle = resolver.resolveSource(source)
    readHandle.close()
    val sourceKind = source.getString("kind")
    val authority = context.packageName + ".fileprovider"
    return when (readHandle) {
      is FileIOResolver.ReadHandle.FilePath ->
        FileProvider.getUriForFile(context, authority, readHandle.file)
      is FileIOResolver.ReadHandle.FileDescriptor,
      is FileIOResolver.ReadHandle.Stream ->
        if (sourceKind == "contentUri") {
          Uri.parse(source.getString("uri")!!)
        } else {
          FileProvider.getUriForFile(context, authority, resolver.resolveSourceToFilePath(source))
        }
    }
  }

  /** The common type of several files: one type stays, one top-level type becomes a wildcard subtype, else any type. */
  private fun commonMimeType(types: List<String>): String {
    val distinct = types.distinct()
    if (distinct.size == 1) return distinct[0]
    val tops = distinct.map { it.substringBefore('/') }.distinct()
    return if (tops.size == 1) "${tops[0]}/*" else "*/*"
  }

  /**
   * Opens the chooser for one or more files. Resolves once the chooser is shown;
   * Android does not report whether the user shared, so `completed` is null.
   */
  fun shareFiles(
    sources: ReadableArray,
    options: ReadableMap?,
    promise: Promise,
  ) {
    try {
      if (sources.size() == 0) {
        throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "shareFiles needs at least one source")
      }
      val uris = (0 until sources.size()).map { i ->
        val source = sources.getMap(i)
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Each source must be an object")
        uriForShare(source)
      }
      val requestedType = options?.takeIf { it.hasKey("mimeType") }?.getString("mimeType").orEmpty()
      val effectiveMimeType = requestedType.ifEmpty {
        commonMimeType(uris.map { context.contentResolver.getType(it) ?: "application/octet-stream" })
      }

      val shareIntent = if (uris.size == 1) {
        Intent(Intent.ACTION_SEND).apply { putExtra(Intent.EXTRA_STREAM, uris[0]) }
      } else {
        Intent(Intent.ACTION_SEND_MULTIPLE).apply {
          putParcelableArrayListExtra(Intent.EXTRA_STREAM, ArrayList(uris))
        }
      }.apply {
        type = effectiveMimeType
        // ClipData carries the read grant for every URI, not only the first.
        clipData = ClipData.newRawUri(null, uris[0]).also { clip ->
          uris.drop(1).forEach { clip.addItem(ClipData.Item(it)) }
        }
        addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
      }
      val chooserTitle = options?.takeIf { it.hasKey("title") }?.getString("title").orEmpty().ifEmpty { "Share" }
      val chooser = Intent.createChooser(shareIntent, chooserTitle)
      chooser.addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
      chooser.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
      context.startActivity(chooser)
      promise.resolve(
        Arguments.createMap().apply {
          putNull("completed")
          putNull("activityType")
        },
      )
    } catch (e: FileIOException) {
      promise.reject(e.code, e.message, e)
    } catch (e: Exception) {
      Log.e(logTag, "shareFiles error", e)
      promise.reject(FileIOErrorCodes.READ_FAILED, "Failed to share files: ${e.message}", e)
    }
  }

  fun cancelFileIO(operationId: String, promise: Promise) {
    NativeCancel.cancel(operationId)
    promise.resolve(null)
  }

  /**
   * Resolve a FileSource to a local file path.
   * Used by audio buffer import and conversion to get a path for FFmpeg.
   */
  fun resolveSourceToFilePath(source: ReadableMap): File = resolver.resolveSourceToFilePath(source)

  /**
   * Resolve a FileDestination to a WriteHandle.
   * Used by audio conversion to write encoder output.
   */
  fun resolveDestination(
    destination: ReadableMap,
    overwrite: Boolean = true,
    createParentDirectories: Boolean = false,
  ): FileIOResolver.WriteHandle =
    resolver.resolveDestination(destination, overwrite, createParentDirectories)

  /**
   * Resolve a FileSource to a ReadHandle.
   * Used by audio buffer import to support direct fd-backed reads.
   */
  fun resolveSource(source: ReadableMap): FileIOResolver.ReadHandle = resolver.resolveSource(source)

  /**
   * Path FFmpeg / libavformat can open. `apkAsset` is a cache file after
   * [FileIOResolver.resolveSource]. Stream-only sources (content URI without
   * a PFD) are copied to `<cache>/fileio_nofd/` with a cache hit on reuse.
   * Caller must [close][DemuxableOpenedSource.close] after native open.
   */
  fun resolveDemuxableSource(source: ReadableMap): DemuxableOpenedSource =
    resolver.resolveDemuxableSource(source)

  /**
   * Seekable path or PFD for document/ and pdf/. `apkAsset` is copied to
   * cache then opened as a path. Throws [FileIOException] for a stream or a
   * PFD with no length.
   */
  fun openSeekableSource(source: ReadableMap): SeekableOpenedSource =
    resolver.resolveSeekableSource(source)

  /**
   * Same as [openSeekableSource], mapping failures onto [openFailedCode]
   * (DOCUMENT_OPEN_FAILED / PDF_OPEN_FAILED).
   */
  fun openSeekableSourceOrReject(
    source: ReadableMap,
    promise: Promise,
    openFailedCode: String,
    logTag: String,
  ): SeekableOpenedSource? {
    return try {
      val opened = openSeekableSource(source)
      if (opened.path.isNotEmpty()) {
        Log.i(logTag, "open path=${opened.path}")
      } else {
        Log.i(logTag, "open fd=${opened.fd}")
      }
      opened
    } catch (e: FileIOException) {
      Log.w(logTag, "reject seekable source: ${e.message}")
      promise.reject(openFailedCode, "$openFailedCode: ${e.message}", e)
      null
    } catch (e: Exception) {
      Log.w(logTag, "resolveSource failed: ${e.message}")
      promise.reject(openFailedCode, "Failed to resolve FileSource: ${e.message}", e)
      null
    }
  }

  /**
   * Removes stale scratch files under [ReactApplicationContext.getCacheDir] if the app was killed
   * mid-save (no [finally] ran to delete them). Targets:
   *
   * - `fileio_save_*` — temp path used when encoding to a [FileIOResolver.WriteHandle.Stream] destination.
   * - `fileio_tmp_*` — temp files from [FileIOResolver.resolveSourceToFilePath] stream→disk copy.
   * - `fileio-staging/fileio-temp-*` — same naming as the example app’s `saveAudioAsFile` staging step.
   *
   * Persistent caches: `fileio_apkasset/` is not swept. `fileio_nofd/` is evicted
   * by [NoFdCache] (LRU + age, unpinned only), not by this scratch sweep.
   *
   * Only files with [File.lastModified] older than [maxAgeMs] are deleted (default 1 hour, same order of
   * magnitude as [com.sherpaonnx.audio.pipeline.OfflineEntry.sweepOrphanedTempFiles]).
   */
  fun sweepStaleFileioScratchFiles(maxAgeMs: Long = 3_600_000L) {
    val cacheDir = context.cacheDir
    val threshold = System.currentTimeMillis() - maxAgeMs
    fun tryDeleteIfStale(f: File) {
      try {
        if (f.isFile && f.lastModified() < threshold) {
          f.delete()
        }
      } catch (_: Exception) {
      }
    }
    try {
      cacheDir.listFiles()?.forEach { child ->
        val n = child.name
        if (child.isFile && (n.startsWith("fileio_save_") || n.startsWith("fileio_tmp_"))) {
          tryDeleteIfStale(child)
        }
      }
    } catch (_: Exception) {
    }
    try {
      val staging = File(cacheDir, "fileio-staging")
      if (staging.isDirectory) {
        staging.listFiles()?.forEach { child ->
          if (child.isFile && child.name.startsWith("fileio-temp-")) {
            tryDeleteIfStale(child)
          }
        }
      }
    } catch (_: Exception) {
    }
  }

  private fun emitProgress(operationId: String, bytesTransferred: Long, totalBytes: Long, percent: Int) {
    try {
      val eventEmitter = context.getJSModule(DeviceEventManagerModule.RCTDeviceEventEmitter::class.java)
      val payload = Arguments.createMap().apply {
        putString("operationId", operationId)
        putDouble("bytesTransferred", bytesTransferred.toDouble())
        putDouble("totalBytes", totalBytes.toDouble())
        putInt("percent", percent)
      }
      eventEmitter.emit("fileIOProgress", payload)
    } catch (_: Exception) {
      // Ignore if JS module not available
    }
  }
}
