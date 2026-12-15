package com.sherpaonnx.assets.core

import android.util.Log
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.sherpaonnx.fileio.ApkAssetCache
import com.sherpaonnx.fileio.apkStamp
import java.io.File

internal class AssetPathResolver(
  private val context: ReactApplicationContext,
  private val logTag: String,
) {
  private val assetCache by lazy {
    val apk = context.packageManager.getPackageInfo(context.packageName, 0)
    ApkAssetCache(
      File(context.filesDir, "sherpa_bundled_assets"),
      apk.apkStamp(),
      { context.assets.open(it) },
      { Log.w(logTag, it) },
      legacyFilesDir = context.filesDir.takeIf { apk.firstInstallTime < apk.lastUpdateTime },
      legacyBeforeMs = apk.lastUpdateTime,
    )
  }

  fun resolveBundledAssetPath(relativePath: String, promise: Promise) {
    try {
      val path = relativePath.trim()
      if (path.isEmpty()) {
        throw IllegalArgumentException("Relative path is required")
      }

      Log.i(logTag, "resolveBundledAssetPath: relativePath=$path")

      val resolvedPath = resolveAssetPath(path)

      Log.i(logTag, "resolveBundledAssetPath: resolved=$resolvedPath")
      promise.resolve(resolvedPath)
    } catch (e: Exception) {
      val errorMessage =
        "Failed to resolve bundled asset path: ${e.message ?: e.javaClass.simpleName}"
      Log.e(logTag, errorMessage, e)
      promise.reject("ASSETS_PATH_RESOLVE_FAILED", errorMessage, e)
    }
  }

  fun resolveAssetPath(assetPath: String): String {
    val path = assetPath.split('/').filter { it.isNotEmpty() }.joinToString("/")
    require(path.isNotEmpty()) { "Relative path is required" }
    return assetCache.resolve(path) { context.assets.list(it) }.absolutePath
  }
}
