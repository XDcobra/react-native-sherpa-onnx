package com.sherpaonnx.fileio

import android.net.Uri
import android.os.ParcelFileDescriptor
import android.util.Log
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReadableMap
import com.sherpaonnx.fileio.core.SherpaOnnxContentUriUtils
import java.io.Closeable
import java.io.File
import java.io.FileInputStream
import java.io.InputStream
import java.io.OutputStream
import java.security.MessageDigest
import java.util.concurrent.atomic.AtomicBoolean

private const val LOG_TAG = "SherpaOnnxFileIO"

/**
 * Central resolver for FileSource / FileDestination.
 * All file I/O operations go through this to avoid duplicated URI/path logic.
 */
internal class FileIOResolver(private val context: ReactApplicationContext) {
  private val noFdCache = NoFdCache(context.cacheDir) { Log.i(LOG_TAG, it) }

  /** Stamped with the installed APK so a cache from an older build is never served. */
  private val apkAssetCache by lazy {
    val info = context.packageManager.getPackageInfo(context.packageName, 0)
    val stamp = "${info.lastUpdateTime}:${info.versionName}"
    ApkAssetCache(
      File(context.cacheDir, "fileio_apkasset"),
      stamp,
      { context.assets.open(it) },
      { Log.w(LOG_TAG, "apkAsset $it") },
    )
  }

  init {
    noFdCache.evict()
  }

  fun configureNoFdCache(maxBytes: Long?, maxAgeMs: Long?) {
    noFdCache.configure(maxBytes, maxAgeMs)
  }

  fun isNofdCachePath(path: String): Boolean = noFdCache.isCachePath(path)

  /** Resolved read handle. Caller must close. */
  sealed class ReadHandle : Closeable {
    /** Local file — can be passed to APIs that require a path. */
    class FilePath(val file: File) : ReadHandle() {
      override fun close() {}
    }

    /** Seekable file descriptor path (e.g. /proc/self/fd/<n>). */
    class FileDescriptor(
      val pfd: ParcelFileDescriptor,
      val fdPath: String,
      val length: Long?,
    ) : ReadHandle() {
      override fun close() = pfd.close()
    }

    /** Content stream — for streaming reads (no random access). */
    class Stream(val inputStream: InputStream, val length: Long?) : ReadHandle() {
      override fun close() = inputStream.close()
    }
  }

  /** Resolved write handle. Caller must close. */
  sealed class WriteHandle : Closeable {
    /** Local file path. */
    class FilePath(val file: File) : WriteHandle() {
      /**
       * Call immediately before opening [file] for a write that truncates it in place (never
       * earlier: a request that fails validation must leave the file alone). See
       * [FileIOResolver.prepareForOverwrite].
       */
      fun prepareForOverwrite() = FileIOResolver.prepareForOverwrite(file)

      override fun close() {}
    }

    /** SAF output stream — for streaming writes. */
    class Stream(
      val outputStream: OutputStream,
      val resultUri: Uri,
    ) : WriteHandle() {
      override fun close() = outputStream.close()
    }
  }

  fun resolveSource(source: ReadableMap): ReadHandle {
    val kind = source.getString("kind")
      ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'kind' in source")

    return when (kind) {
      "fs" -> {
        val path = source.getString("path")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'path' in fs source")
        val file = File(path)
        if (!file.exists()) throw FileIOException(FileIOErrorCodes.NOT_FOUND, "Source file not found: $path")
        if (!file.canRead()) throw FileIOException(FileIOErrorCodes.PERMISSION_DENIED, "Cannot read file: $path")
        ReadHandle.FilePath(file)
      }

      "app" -> {
        val base = source.getString("base")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'base' in app source")
        val path = source.getString("path")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'path' in app source")
        val file = when (base) {
          "apkAsset" -> resolveApkAssetFile(path)
          "appBundle" -> throw FileIOException(
            FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
            "appBundle is iOS-only"
          )
          else -> resolveAppPath(base, path)
        }
        if (!file.exists()) throw FileIOException(FileIOErrorCodes.NOT_FOUND, "Source file not found: ${file.absolutePath}")
        if (!file.canRead()) throw FileIOException(FileIOErrorCodes.PERMISSION_DENIED, "Cannot read file: ${file.absolutePath}")
        ReadHandle.FilePath(file)
      }

      "contentUri" -> {
        val uriStr = source.getString("uri")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'uri' in contentUri source")
        val uri = Uri.parse(uriStr)
        val resolver = context.contentResolver
        val knownLength = queryContentLength(uri)

        var fdSecurityException: SecurityException? = null
        val pfd = try {
          resolver.openFileDescriptor(uri, "r")
        } catch (e: SecurityException) {
          fdSecurityException = e
          null
        } catch (_: Exception) {
          null
        }

        if (pfd != null) {
          val fdLength = pfd.statSize.takeIf { it >= 0 } ?: knownLength
          ReadHandle.FileDescriptor(
            pfd = pfd,
            fdPath = "/proc/self/fd/${pfd.fd}",
            length = fdLength,
          )
        } else {
          val inputStream = try {
            resolver.openInputStream(uri)
          } catch (e: SecurityException) {
            throw FileIOException(FileIOErrorCodes.PERMISSION_DENIED, "No permission for URI: $uriStr", fdSecurityException ?: e)
          } ?: throw FileIOException(FileIOErrorCodes.NOT_FOUND, "Cannot open input stream for URI: $uriStr")

          ReadHandle.Stream(inputStream, knownLength)
        }
      }

      "securityScoped" -> throw FileIOException(
        FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
        "securityScoped is not supported on Android"
      )

      "pad" -> {
        val packName = source.getString("packName")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'packName' in pad source")
        val path = source.getString("path")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'path' in pad source")

        val assetPackPath = try {
          val assetPackManager = com.google.android.play.core.assetpacks.AssetPackManagerFactory.getInstance(context)
          val location = assetPackManager.getPackLocation(packName)
          location?.assetsPath()
        } catch (e: Exception) {
          null
        } ?: throw FileIOException(FileIOErrorCodes.RESOLVE_FAILED, "Cannot resolve PAD pack: $packName")

        val file = resolveInside(File(assetPackPath), path)
        if (!file.exists()) throw FileIOException(FileIOErrorCodes.NOT_FOUND, "PAD asset not found: ${file.absolutePath}")
        ReadHandle.FilePath(file)
      }

      else -> throw FileIOException(
        FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND,
        "Unknown source kind: $kind"
      )
    }
  }

  /**
   * Filesystem path FFmpeg / libavformat can open.
   *
   * - [ReadHandle.FilePath]: as-is. `apkAsset` is already a cache file
   *   ([resolveApkAssetFile]).
   * - [ReadHandle.FileDescriptor]: `/proc/self/fd/N`. Caller must keep this
   *   handle open until native `open()` has duplicated the fd.
   * - [ReadHandle.Stream]: copy into `<cache>/fileio_nofd/<sha256>` (same
   *   identity → cache hit). Video demux needs a seekable file; a
   *   content-URI stream has none.
   */
  fun resolveDemuxableSource(source: ReadableMap): DemuxableOpenedSource {
    val handle = resolveSource(source)
    return when (handle) {
      is ReadHandle.FilePath -> {
        Log.i(LOG_TAG, "demux FilePath path=${handle.file.absolutePath}")
        wrapDemux(handle.file.absolutePath, handle)
      }
      is ReadHandle.FileDescriptor -> {
        Log.i(LOG_TAG, "demux FileDescriptor fdPath=${handle.fdPath} len=${handle.length}")
        wrapDemux(handle.fdPath, handle)
      }
      is ReadHandle.Stream -> {
        try {
          val file = materializeStreamToManagedCache(handle, source)
          wrapDemux(file.absolutePath, ReadHandle.FilePath(file))
        } finally {
          try {
            handle.close()
          } catch (_: Exception) {
          }
        }
      }
    }
  }

  private fun wrapDemux(path: String, handle: ReadHandle): DemuxableOpenedSource {
    if (!noFdCache.isCachePath(path)) {
      return DemuxableOpenedSource(path, handle)
    }
    noFdCache.pin(path)
    try {
      noFdCache.touch(File(path))
      noFdCache.evict()
    } catch (e: Exception) {
      noFdCache.unpin(path)
      throw e
    }
    return DemuxableOpenedSource(path, handle) { noFdCache.unpin(path) }
  }

  /**
   * document/ and pdf/: path or PFD after resolve. `apkAsset` is copied to
   * cache by [resolveSource] then opened as a path. Streams still fail.
   */
  fun resolveSeekableSource(source: ReadableMap): SeekableOpenedSource {
    val handle = resolveSource(source)
    return when (handle) {
      is ReadHandle.FilePath ->
        SeekableOpenedSource(handle.file.absolutePath, -1, handle)
      is ReadHandle.FileDescriptor -> {
        val len = handle.length
        if (len != null && len <= 0L) {
          handle.close()
          throw FileIOException(
            FileIOErrorCodes.READ_FAILED,
            "file descriptor has no seekable length",
          )
        }
        SeekableOpenedSource("", handle.pfd.fd, handle)
      }
      is ReadHandle.Stream -> {
        handle.close()
        throw FileIOException(
          FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND,
          "source is not seekable (requires a filesystem path or ParcelFileDescriptor)",
        )
      }
    }
  }

  companion object {
    /**
     * Call immediately before [file] is opened for a write that truncates it in place. When an
     * audio buffer maps the file at this path (a spool it adopted), it is unlinked first, so the
     * write goes to a new file and the buffer keeps reading the old one. Throws
     * [FileIOErrorCodes.WRITE_FAILED] when the mapped file cannot be unlinked, instead of
     * truncating the mapped inode.
     */
    fun prepareForOverwrite(file: File) {
      val result = try {
        com.sherpaonnx.audio.pipeline.AudioBufferNative.nativePrepareForOverwrite(file.absolutePath)
      } catch (_: UnsatisfiedLinkError) {
        // The native library is not loaded (JVM unit tests): nothing can be mapped then.
        0
      }
      if (result == 2) {
        throw FileIOException(
          FileIOErrorCodes.WRITE_FAILED,
          "AUDIO_FILE_WRITE_FAILED: the file is mapped by an audio buffer and cannot be replaced: ${file.absolutePath}",
          refusedByAudioBuffer = true,
        )
      }
    }
  }

  /** Only for the new document returned by createDocumentInDirectory, never an arbitrary URI. */
  fun deleteCreatedDocument(uri: Uri) {
    try {
      android.provider.DocumentsContract.deleteDocument(context.contentResolver, uri)
    } catch (e: Exception) {
      Log.w(LOG_TAG, "Cannot remove incomplete document", e)
    }
  }

  fun resolveDestination(
    destination: ReadableMap,
    overwrite: Boolean = true,
    createParentDirectories: Boolean = false,
  ): WriteHandle {
    val kind = destination.getString("kind")
      ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'kind' in destination")

    return when (kind) {
      "fs" -> {
        val path = destination.getString("path")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'path' in fs destination")
        val file = File(path)
        if (file.exists() && !overwrite) {
          throw FileIOException(FileIOErrorCodes.ALREADY_EXISTS, "Destination already exists: $path")
        }
        if (createParentDirectories) {
          file.parentFile?.mkdirs()
        }
        WriteHandle.FilePath(file)
      }

      "app" -> {
        val base = destination.getString("base")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'base' in app destination")
        val path = destination.getString("path")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'path' in app destination")
        val file = resolveAppPath(base, path)
        if (file.exists() && !overwrite) {
          throw FileIOException(FileIOErrorCodes.ALREADY_EXISTS, "Destination already exists: ${file.absolutePath}")
        }
        if (createParentDirectories) {
          file.parentFile?.mkdirs()
        }
        WriteHandle.FilePath(file)
      }

      "contentUri" -> {
        val uriStr = destination.getString("uri")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'uri' in contentUri destination")
        val uri = Uri.parse(uriStr)
        val resolver = context.contentResolver

        // Always use OutputStream for content:// document targets (same strategy as contentTree).
        // Do not use openFileDescriptor(rw) for seekable audio encode: native encoders fopen("/proc/self/fd/…")
        // is unreliable for many provider-backed URIs. SherpaOnnxModule resolves Stream destinations to a
        // cache temp file for encode, then copies bytes into this stream.
        val outputStream = try {
          resolver.openOutputStream(uri, "w")
        } catch (e: SecurityException) {
          throw FileIOException(FileIOErrorCodes.PERMISSION_DENIED, "No permission for URI: $uriStr", e)
        } ?: throw FileIOException(FileIOErrorCodes.WRITE_FAILED, "Cannot open output stream for URI: $uriStr")
        WriteHandle.Stream(outputStream, uri)
      }

      "contentTree" -> {
        val treeUriStr = destination.getString("treeUri")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'treeUri' in contentTree destination")
        val filename = destination.getString("filename")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'filename' in contentTree destination")
        val mimeType = destination.getString("mimeType")
          ?: throw FileIOException(FileIOErrorCodes.INVALID_ARGUMENT, "Missing 'mimeType' in contentTree destination")
        val treeUri = Uri.parse(treeUriStr)
        val resolver = context.contentResolver

        val docUri = try {
          SherpaOnnxContentUriUtils.createDocumentInDirectory(resolver, treeUri, filename, mimeType)
        } catch (e: SecurityException) {
          throw FileIOException(FileIOErrorCodes.PERMISSION_DENIED, "No permission for tree URI: $treeUriStr", e)
        } catch (e: Exception) {
          throw FileIOException(FileIOErrorCodes.WRITE_FAILED, "Failed to create document in tree: ${e.message}", e)
        }

        // SAF tree document: always OutputStream. Audio encode uses a temp file then copies (see SherpaOnnxModule).
        val outputStream = try {
          checkNotNull(resolver.openOutputStream(docUri, "w")) { "Output stream is null for created document" }
        } catch (e: Exception) {
          deleteCreatedDocument(docUri)
          throw FileIOException(FileIOErrorCodes.WRITE_FAILED, "Cannot open output stream for created document", e)
        }
        WriteHandle.Stream(outputStream, docUri)
      }

      "securityScoped" -> throw FileIOException(
        FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
        "securityScoped is not supported on Android"
      )

      else -> throw FileIOException(
        FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND,
        "Unknown destination kind: $kind"
      )
    }
  }

  /**
   * Resolve a source to a local file path. If the source is a stream (contentUri),
   * copies to a temp file in cache first.
   */
  fun resolveSourceToFilePath(source: ReadableMap): File {
    val handle = resolveSource(source)
    return when (handle) {
      is ReadHandle.FilePath -> handle.file
      is ReadHandle.FileDescriptor -> {
        handle.use { h ->
          val tmpFile = File(context.cacheDir, "fileio_tmp_${java.util.UUID.randomUUID()}")
          FileInputStream(h.pfd.fileDescriptor).use { input ->
            tmpFile.outputStream().use { out ->
              input.copyTo(out, 65536)
            }
          }
          tmpFile
        }
      }
      is ReadHandle.Stream -> {
        handle.use { h ->
          val tmpFile = File(context.cacheDir, "fileio_tmp_${java.util.UUID.randomUUID()}")
          tmpFile.outputStream().use { out ->
            h.inputStream.copyTo(out, 65536)
          }
          tmpFile
        }
      }
    }
  }

  /**
   * Copy a non-FD stream into `<cache>/fileio_nofd/<sha256>[.ext]`.
   * Identity is `kind|uri|path|packName`; same source → cache hit.
   */
  private fun materializeStreamToManagedCache(
    handle: ReadHandle.Stream,
    source: ReadableMap,
  ): File {
    val cacheRoot = File(context.cacheDir, NoFdCache.DIR_NAME).canonicalFile
    cacheRoot.mkdirs()
    val key = sha256Hex(demuxCacheIdentity(source))
    val ext = extensionHint(source)
    val outFile = resolveInside(cacheRoot, key + ext)
    val knownLen = handle.length?.takeIf { it > 0L }
    if (outFile.exists() && outFile.isFile && outFile.length() > 0L) {
      if (knownLen == null || outFile.length() == knownLen) {
        Log.i(LOG_TAG, "nofd cache hit path=${outFile.absolutePath}")
        return outFile
      }
      Log.i(
        LOG_TAG,
        "nofd cache stale path=${outFile.absolutePath} size=${outFile.length()} expected=$knownLen — recopy",
      )
    }
    val tmpFile = File.createTempFile(key, ".tmp", cacheRoot)
    Log.i(LOG_TAG, "nofd copy -> ${outFile.absolutePath}")
    try {
      tmpFile.outputStream().use { out ->
        handle.inputStream.copyTo(out, 65536)
      }
    } catch (e: Exception) {
      try {
        tmpFile.delete()
      } catch (_: Exception) {
      }
      throw FileIOException(
        FileIOErrorCodes.READ_FAILED,
        "Failed to materialize stream source for demux: ${e.message}",
        e,
      )
    }
    if (outFile.exists()) {
      try {
        outFile.delete()
      } catch (_: Exception) {
      }
    }
    if (!tmpFile.renameTo(outFile)) {
      try {
        tmpFile.copyTo(outFile, overwrite = true)
        tmpFile.delete()
      } catch (e: Exception) {
        try {
          tmpFile.delete()
        } catch (_: Exception) {
        }
        throw FileIOException(
          FileIOErrorCodes.WRITE_FAILED,
          "Failed to commit nofd cache file: ${e.message}",
          e,
        )
      }
    }
    return outFile
  }

  private fun demuxCacheIdentity(source: ReadableMap): String {
    val kind = source.getString("kind") ?: "unknown"
    val ident = when (kind) {
      "contentUri" -> source.getString("uri").orEmpty()
      "fs" -> source.getString("path").orEmpty()
      "app" -> "${source.getString("base").orEmpty()}:${source.getString("path").orEmpty()}"
      "pad" -> "${source.getString("packName").orEmpty()}:${source.getString("path").orEmpty()}"
      "securityScoped" -> source.getString("uri").orEmpty()
      else -> "$kind:${source.getString("path").orEmpty()}:${source.getString("uri").orEmpty()}"
    }
    return "$kind|$ident"
  }

  private fun extensionHint(source: ReadableMap): String {
    val name = sequenceOf(
      source.getString("displayName"),
      source.getString("path"),
      source.getString("uri"),
    ).mapNotNull { it?.trim()?.takeIf { s -> s.isNotEmpty() } }.firstOrNull()
      ?: return ""
    val slash = name.lastIndexOf('/')
    val leaf = if (slash >= 0) name.substring(slash + 1) else name
    val dot = leaf.lastIndexOf('.')
    if (dot <= 0 || dot == leaf.length - 1) {
      return ""
    }
    val ext = leaf.substring(dot + 1).lowercase()
    return if (ext.isNotEmpty() && ext.length <= 8 && ext.all { it.isLetterOrDigit() }) {
      ".$ext"
    } else {
      ""
    }
  }

  private fun sha256Hex(value: String): String {
    val digest = MessageDigest.getInstance("SHA-256").digest(value.toByteArray(Charsets.UTF_8))
    return digest.joinToString("") { b -> "%02x".format(b.toInt() and 0xff) }
  }

  private fun resolveAppPath(base: String, relativePath: String): File {
    val baseDir = when (base) {
      "cache" -> context.cacheDir
      "documents" -> File(context.filesDir, "docs")
      "files" -> context.filesDir
      "tmp" -> File(context.cacheDir, "tmp")
      "externalFiles" -> context.getExternalFilesDir(null)
        ?: throw FileIOException(FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM, "No external files directory available")
      "apkAsset" -> throw FileIOException(
        FileIOErrorCodes.INVALID_ARGUMENT,
        "apkAsset must be resolved via resolveApkAssetFile(), not resolveAppPath()"
      )
      "appBundle" -> throw FileIOException(
        FileIOErrorCodes.UNSUPPORTED_ON_PLATFORM,
        "appBundle is iOS-only"
      )
      else -> throw FileIOException(FileIOErrorCodes.UNSUPPORTED_LOCATION_KIND, "Unknown AppBaseDir: $base")
    }
    return resolveInside(baseDir, relativePath)
  }

  /**
   * Materialize a path under `android/app/src/main/assets/` to a readable cache file.
   * Used for {@code app} + {@code apkAsset} {@link FileSource} reads (probe/decode/encode/copy).
   */
  private fun resolveApkAssetFile(relativePath: String): File {
    val assetPath = relativePath.trim().removePrefix("/")
    if (assetPath.isEmpty() || assetPath.contains("..")) {
      throw FileIOException(FileIOErrorCodes.PATH_TRAVERSAL_BLOCKED, "Invalid apkAsset path: $relativePath")
    }
    try {
      val file = apkAssetCache.resolve(assetPath)
      Log.i(LOG_TAG, "apkAsset path=${file.absolutePath} size=${file.length()}")
      return file
    } catch (e: SecurityException) {
      throw FileIOException(FileIOErrorCodes.PATH_TRAVERSAL_BLOCKED, "apkAsset path escapes cache root", e)
    } catch (e: java.io.FileNotFoundException) {
      throw FileIOException(
        FileIOErrorCodes.NOT_FOUND,
        "APK asset not found: $assetPath (expected under app/src/main/assets/)",
        e,
      )
    } catch (e: java.io.IOException) {
      throw FileIOException(
        FileIOErrorCodes.WRITE_FAILED,
        "Failed to materialize APK asset to cache: $assetPath — ${e.message}",
        e,
      )
    } catch (e: Exception) {
      throw FileIOException(
        FileIOErrorCodes.READ_FAILED,
        "Failed to read APK asset: $assetPath — ${e.message}",
        e,
      )
    }
  }

  private fun queryContentLength(uri: Uri): Long? {
    val resolver = context.contentResolver
    return try {
      var length: Long? = null
      resolver.query(uri, arrayOf(android.provider.OpenableColumns.SIZE), null, null, null)?.use { cursor ->
        if (cursor.moveToFirst()) {
          val idx = cursor.getColumnIndex(android.provider.OpenableColumns.SIZE)
          if (idx >= 0 && !cursor.isNull(idx)) {
            length = cursor.getLong(idx)
          }
        }
      }
      length
    } catch (_: Exception) {
      null
    }
  }
}

/** Seekable path or borrowed PFD for document/ and pdf/. Caller must [close]. */
internal class SeekableOpenedSource(
  val path: String,
  val fd: Int,
  private val handle: FileIOResolver.ReadHandle,
) : Closeable {
  override fun close() = handle.close()
}

/**
 * Path FFmpeg can open. For [FileIOResolver.ReadHandle.FileDescriptor] the
 * handle stays open until [close] so `/proc/self/fd/N` remains valid through
 * native `open()`.
 */
internal class DemuxableOpenedSource(
  val path: String,
  private val handle: FileIOResolver.ReadHandle,
  private val onClose: (() -> Unit)? = null,
) : Closeable {
  private val closed = AtomicBoolean(false)

  override fun close() {
    if (!closed.compareAndSet(false, true)) return
    try {
      handle.close()
    } finally {
      try {
        onClose?.invoke()
      } catch (_: Exception) {
      }
    }
  }
}
