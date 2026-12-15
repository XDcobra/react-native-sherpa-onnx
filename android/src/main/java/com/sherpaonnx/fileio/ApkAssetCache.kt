package com.sherpaonnx.fileio

import android.content.Context
import java.io.File
import java.io.IOException
import java.io.InputStream

/**
 * Persistent cache of APK assets materialized to plain files (FFmpeg and the
 * image decoders need a seekable path).
 *
 * The cache lives in `cacheDir`, which survives `adb install -r` and app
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
) {
  private val completedDirectories = mutableSetOf<File>()

  /** Returns a materialized file, or a complete tree when [listAssets] identifies a directory. */
  @Synchronized
  fun resolve(assetPath: String, listAssets: ((String) -> Array<String>?)? = null): File {
    val canonicalRoot = root.canonicalFile
    val outFile = enclosedPath(canonicalRoot, assetPath)
    ensureStamp(canonicalRoot)
    return materialize(canonicalRoot, assetPath, outFile, listAssets)
  }

  private fun enclosedPath(canonicalRoot: File, assetPath: String): File {
    val outFile = File(canonicalRoot, assetPath.replace('/', File.separatorChar)).canonicalFile
    if (!outFile.path.startsWith(canonicalRoot.path + File.separator) ||
      outFile == File(canonicalRoot, STAMP_FILE)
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
  ): File {
    if (outFile.isFile) return outFile
    if (outFile in completedDirectories && outFile.isDirectory && outFile.list()?.isNotEmpty() == true) {
      return outFile
    }
    val children = listAssets?.invoke(assetPath)
    if (!children.isNullOrEmpty()) {
      for (name in children) {
        val childPath = "$assetPath/$name"
        materialize(canonicalRoot, childPath, enclosedPath(canonicalRoot, childPath), listAssets)
      }
      completedDirectories += outFile
      return outFile
    }

    val parent = outFile.parentFile ?: throw IOException("No parent for $outFile")
    parent.mkdirs()
    val part = File.createTempFile("asset-", ".part", parent)
    try {
      openAsset(assetPath).use { input ->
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
    marker.writeText(stamp)
  }

  private companion object {
    const val STAMP_FILE = ".apk-stamp"
  }
}

internal fun Context.installedApkStamp(): String {
  val info = packageManager.getPackageInfo(packageName, 0)
  return "${info.lastUpdateTime}:${info.versionName}"
}
