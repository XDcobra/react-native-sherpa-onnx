package com.sherpaonnx.fileio

import android.content.Context
import android.content.pm.PackageInfo
import java.io.DataInputStream
import java.io.File
import java.io.FileNotFoundException
import java.io.IOException
import java.io.InputStream

/**
 * Persistent cache of APK assets materialized to plain files (FFmpeg and the
 * image decoders need a seekable path).
 *
 * The cache lives in cacheDir or filesDir and survives `adb install -r` and app
 * updates. A file cached from an earlier build of the app therefore must never
 * be served for a newer build: [stamp] identifies the installed APK and a
 * mismatch drops the whole cache. Copies go to a `.part` file and are renamed
 * when complete, so an interrupted copy never leaves a truncated file that
 * later reads as a cache hit.
 */
internal class ApkAssetCache(
  private val root: File,
  private val stamp: String,
  private val openAsset: (String) -> InputStream,
  /** Called with a description of what was dropped when the cache belongs to another APK. */
  private val onPurge: (String) -> Unit = {},
  /** Only AssetPathResolver used the old filesDir layout. */
  private val legacyFilesDir: File? = null,
  private val legacyBeforeMs: Long = 0,
) {
  private val completedDirectories = mutableSetOf<File>()

  /** Returns a materialized file, or a complete tree when [listAssets] identifies a directory. */
  @Synchronized
  fun resolve(assetPath: String, listAssets: ((String) -> Array<String>?)? = null): File {
    val canonicalRoot = root.canonicalFile
    val outFile = enclosedPath(canonicalRoot, assetPath)
    ensureStamp(canonicalRoot)
    // The old resolver put single-component requests (including folders)
    // under models/ and retained the full relative path for nested requests.
    val legacy = legacyFilesDir?.takeIf {
      File(canonicalRoot, MIGRATE_FILE).isFile &&
        assetPath.split('/').none { it == "." || it == ".." || it.isEmpty() }
    }?.let { File(it.canonicalFile, if ('/' in assetPath) assetPath else "models/$assetPath") }
    return materialize(canonicalRoot, assetPath, outFile, listAssets, legacy)
  }

  private fun enclosedPath(canonicalRoot: File, assetPath: String): File {
    val outFile = File(canonicalRoot, assetPath.replace('/', File.separatorChar)).canonicalFile
    if (!outFile.path.startsWith(canonicalRoot.path + File.separator) ||
      outFile.relativeTo(canonicalRoot).path.substringBefore('/') in RESERVED
    ) {
      throw SecurityException("Invalid apkAsset cache path: $assetPath")
    }
    return outFile
  }

  private fun materialize(
    canonicalRoot: File,
    assetPath: String,
    outFile: File,
    listAssets: ((String) -> Array<String>?)?,
    legacy: File?,
    retryFromParent: Boolean = true,
  ): File {
    if (outFile.isFile) return outFile
    if (outFile in completedDirectories && outFile.isDirectory && outFile.list()?.isNotEmpty() == true) {
      return outFile
    }
    // AssetManager.list may fail even for a readable regular file.
    val children = try {
      listAssets?.invoke(assetPath)
    } catch (_: IOException) {
      null
    }
    if (!children.isNullOrEmpty()) {
      for (name in children) {
        val childPath = "$assetPath/$name"
        materialize(
          canonicalRoot, childPath, enclosedPath(canonicalRoot, childPath), listAssets,
          legacy?.let { File(it, name) },
        )
      }
      completedDirectories += outFile
      return outFile
    }

    val parent = outFile.parentFile ?: throw IOException("No parent for $outFile")
    parent.mkdirs()
    if (legacy != null && migrateIdenticalFile(canonicalRoot, legacy, assetPath, outFile)) return outFile

    // resolve is serialized. Reuse a reserved staging path even after a process kill.
    val part = File(canonicalRoot, PART_FILE)
    part.delete()
    if (!part.createNewFile()) throw IOException("Cannot create APK asset staging file")
    try {
      val stream = try {
        openAsset(assetPath)
      } catch (missing: FileNotFoundException) {
        // A parent listing can confirm a directory missed by the first
        // lookup. Retry just this entry once, never copy its siblings.
        if (!retryFromParent || listAssets == null) throw missing
        val siblings = try {
          listAssets(assetPath.substringBeforeLast('/', ""))
        } catch (_: IOException) {
          throw missing
        }
        if (siblings?.contains(assetPath.substringAfterLast('/')) != true) throw missing
        part.delete()
        return materialize(canonicalRoot, assetPath, outFile, listAssets, legacy, retryFromParent = false)
      }
      stream.use { input ->
        part.outputStream().use { output -> input.copyTo(output, bufferSize = 64 * 1024) }
      }
      if (!part.renameTo(outFile)) {
        throw IOException("Cannot move ${part.name} to ${outFile.name}")
      }
    } catch (e: Exception) {
      part.delete()
      throw e
    }
    return outFile
  }

  // An old target can also be app data. Never remove a tree or follow a
  // symlink. Move only a regular file matching the requested APK entry.
  private fun migrateIdenticalFile(root: File, old: File, assetPath: String, out: File): Boolean {
    try {
      if (!old.isFile || old.length() == 0L || old.lastModified() !in 1L until legacyBeforeMs ||
        old.canonicalFile != old ||
        old.path.startsWith(root.path + File.separator)
      ) return false
      old.inputStream().use { previous ->
        DataInputStream(openAsset(assetPath)).use { bundled ->
          val a = ByteArray(64 * 1024)
          val b = ByteArray(a.size)
          while (true) {
            val n = previous.read(a)
            if (n < 0) break
            bundled.readFully(b, 0, n)
            for (i in 0 until n) if (a[i] != b[i]) return false
          }
          if (bundled.read() != -1) return false
        }
      }
      return old.renameTo(out)
    } catch (_: IOException) {
      return false
    }
  }

  private fun ensureStamp(canonicalRoot: File) {
    val marker = File(canonicalRoot, STAMP_FILE)
    val current = try {
      if (marker.isFile) marker.readText() else null
    } catch (_: Exception) {
      null
    }
    if (current == stamp) return
    if (canonicalRoot.exists()) {
      val dropped = canonicalRoot.walkTopDown().filter { it.isFile }
        .joinToString(" ") { "${it.relativeTo(canonicalRoot).path}=${it.length()}" }
      onPurge("cache stamp '${current ?: "none"}' != '$stamp', dropped: $dropped")
    }
    completedDirectories.clear()
    if (!canonicalRoot.deleteRecursively() && canonicalRoot.exists()) {
      throw IOException("Cannot clear stale APK asset cache")
    }
    canonicalRoot.mkdirs()
    // Only the first install of this cache can migrate legacy paths. An APK
    // update purges this flag along with the files it materialized.
    if (legacyFilesDir != null && current == null) File(canonicalRoot, MIGRATE_FILE).createNewFile()
    marker.writeText(stamp)
  }

  private companion object {
    const val STAMP_FILE = ".apk-stamp"
    const val MIGRATE_FILE = ".apk-migrate"
    const val PART_FILE = ".apk-copy.part"
    val RESERVED = setOf(STAMP_FILE, MIGRATE_FILE, PART_FILE)
  }
}

internal fun PackageInfo.apkStamp(): String = "$lastUpdateTime:$versionName"

internal fun Context.installedApkStamp(): String = packageManager.getPackageInfo(packageName, 0).apkStamp()
