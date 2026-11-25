package com.sherpaonnx.video

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.os.Build
import android.util.Log

/**
 * Video codec listing for VideoBuffer: [listVideoCodecs] feeds the shared codec
 * catalog, [dumpAll] logs every AVC/HEVC/VP9 codec when debug is on.
 *
 * Secure codecs (`*.secure`, or ones that require the secure-playback feature)
 * only work with protected surfaces and DRM. They are never listed, so no plan
 * can pick them for ordinary decode or encode.
 */
internal object VideoCodecCatalog {
  private const val TAG = "SherpaOnnxCodec"

  data class Entry(
    val name: String,
    val mime: String,
    val encoder: Boolean,
    val hardware: Boolean,
    val minW: Int,
    val minH: Int,
    val maxW: Int,
    val maxH: Int,
    val alignW: Int,
    val alignH: Int,
    val maxBlocks: Long,
    val blockW: Int,
    val blockH: Int,
    val maxInstances: Int,
    val fps1080: Double,
    /** `CodecProfileLevel` profiles the codec lists (native: `codec/CodecProfiles.h`). */
    val profiles: IntArray,
    /**
     * Encoders: `FEATURE_HdrEditing` (API 33+), a 10-bit RGBA input Surface. Without it a
     * 10-bit output Surface is refused (native: `encode/EncoderInputMode.h`).
     */
    val hdrEditing: Boolean = false,
    /** Encoders: `FEATURE_HlgEditing` (API 35+), a 10-bit RGBA input Surface for HLG output. */
    val hlgEditing: Boolean = false,
  )

  fun listVideoCodecs(): List<Entry> {
    val out = ArrayList<Entry>()
    val list = MediaCodecList(MediaCodecList.ALL_CODECS)
    for (mime in arrayOf("video/avc", "video/hevc", "video/x-vnd.on2.vp9")) {
      for (info in list.codecInfos) {
        if (!info.supportedTypes.any { it.equals(mime, ignoreCase = true) }) continue
        if (isSecure(info, mime)) continue
        out.add(toEntry(info, mime))
      }
    }
    return out
  }

  /** Log every AVC/HEVC/VP9 codec. Safe to call on a background thread. */
  fun dumpAll() {
    for (e in listVideoCodecs()) {
      Log.i(
        TAG,
        "codec.catalog.raw name=${e.name} mime=${e.mime} encoder=${if (e.encoder) 1 else 0} " +
          "hw=${if (e.hardware) 1 else 0} max=${e.maxW}x${e.maxH} min=${e.minW}x${e.minH} " +
          "align=${e.alignW}x${e.alignH} blocks=${e.maxBlocks} block=${e.blockW}x${e.blockH} " +
          "inst=${e.maxInstances} fps1080=${e.fps1080.toInt()} " +
          "profiles=${e.profiles.joinToString(",") { "0x" + Integer.toHexString(it) }} " +
          "hdrEditing=${if (e.hdrEditing) 1 else 0} hlgEditing=${if (e.hlgEditing) 1 else 0}",
      )
    }
  }

  private fun toEntry(info: MediaCodecInfo, mime: String): Entry {
    val hardware = isHardware(info)
    var maxW = 0
    var maxH = 0
    var minW = 0
    var minH = 0
    var alignW = 1
    var alignH = 1
    var maxBlocks = 0L
    var blockW = 16
    var blockH = 16
    var inst = 0
    var fps1080 = 0.0
    var profiles = IntArray(0)
    var hdrEditing = false
    var hlgEditing = false
    try {
      val caps = info.getCapabilitiesForType(mime)
      val vc = caps.videoCapabilities
      if (vc != null) {
        minW = vc.supportedWidths.lower
        maxW = vc.supportedWidths.upper
        minH = vc.supportedHeights.lower
        maxH = vc.supportedHeights.upper
        alignW = vc.widthAlignment
        alignH = vc.heightAlignment
        val block = tryInvoke(vc, "getBlockSize")
        blockW = parseBlockDim(block, 0).takeIf { it > 0 } ?: 16
        blockH = parseBlockDim(block, 1).takeIf { it > 0 } ?: 16
        val blocks = tryInvoke(vc, "getSupportedBlocks")
        maxBlocks = Regex("\\d+").findAll(blocks).map { it.value.toLong() }.maxOrNull()
          ?: if (maxW > 0 && maxH > 0) {
            ((maxW + blockW - 1) / blockW).toLong() * ((maxH + blockH - 1) / blockH)
          } else {
            0L
          }
        fps1080 = measuredFps1080(vc).toDouble()
      }
      if (Build.VERSION.SDK_INT >= 23) {
        inst = caps.maxSupportedInstances
      }
      profiles = caps.profileLevels.map { it.profile }.distinct().toIntArray()
      if (info.isEncoder && Build.VERSION.SDK_INT >= 33) {
        hdrEditing = caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_HdrEditing)
      }
      if (info.isEncoder && Build.VERSION.SDK_INT >= 35) {
        hlgEditing = caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_HlgEditing)
      }
    } catch (e: Exception) {
      Log.w(TAG, "codec.catalog entry name=${info.name} mime=$mime failed: ${e.message}")
    }
    return Entry(
      name = info.name,
      mime = mime,
      encoder = info.isEncoder,
      hardware = hardware,
      minW = minW,
      minH = minH,
      maxW = maxW,
      maxH = maxH,
      alignW = alignW,
      alignH = alignH,
      maxBlocks = maxBlocks,
      blockW = blockW,
      blockH = blockH,
      maxInstances = inst,
      fps1080 = fps1080,
      profiles = profiles,
      hdrEditing = hdrEditing,
      hlgEditing = hlgEditing,
    )
  }

  private fun measuredFps1080(vc: MediaCodecInfo.VideoCapabilities): Int {
    if (Build.VERSION.SDK_INT < 29) return 0
    val points = vc.supportedPerformancePoints ?: return 0
    var best = 0
    for (fps in intArrayOf(24, 25, 30, 48, 50, 60, 90, 120, 240)) {
      val probe = MediaCodecInfo.VideoCapabilities.PerformancePoint(1920, 1080, fps)
      for (p in points) {
        if (p.covers(probe)) best = maxOf(best, fps)
      }
    }
    return best
  }

  private fun tryInvoke(target: Any, method: String): String {
    return try {
      val m = target.javaClass.methods.firstOrNull { it.name == method && it.parameterCount == 0 }
        ?: return "-"
      m.invoke(target)?.toString() ?: "-"
    } catch (_: Throwable) {
      "-"
    }
  }

  private fun parseBlockDim(block: String, index: Int): Int {
    // "Point(16, 16)" or "16x16"
    val nums = Regex("\\d+").findAll(block).map { it.value.toInt() }.toList()
    return nums.getOrNull(index) ?: 0
  }

  private fun isSecure(info: MediaCodecInfo, mime: String): Boolean {
    val required = try {
      info.getCapabilitiesForType(mime)
        .isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback)
    } catch (_: Exception) {
      false
    }
    return isSecureCodec(info.name, required)
  }

  private fun isHardware(info: MediaCodecInfo): Boolean {
    val name = info.name.lowercase()
    if (name.startsWith("c2.android.") || name.startsWith("omx.google.")) {
      return false
    }
    if (Build.VERSION.SDK_INT >= 29) {
      return info.isHardwareAccelerated
    }
    return !name.contains("sw") && !name.contains("software")
  }
}

/**
 * A secure decoder/encoder: the platform marks it by requiring
 * `FEATURE_SecurePlayback`; the `.secure` name suffix is the fallback for
 * vendors that only use the name.
 */
internal fun isSecureCodec(name: String, secureFeatureRequired: Boolean): Boolean =
  secureFeatureRequired || name.endsWith(".secure", ignoreCase = true)
