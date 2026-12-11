package com.sherpaonnx.segment.core

/** JNI facade for shared C++ SegmentLinkMapRegistry. */
internal object SegmentLinkMapNative {
  @JvmStatic external fun nativeCreate(textBufferId: String?, audioBufferId: String?): String?

  @JvmStatic
  external fun nativeAddLink(
    linkMapId: String,
    textSegmentId: String,
    speechSegmentId: String,
    linkType: String,
    hasConfidence: Boolean,
    confidence: Float,
    metaJson: String?,
  ): String?

  /** Throws NativeCodedException `SEGMENT_LINK_MAP_NOT_FOUND` / `SEGMENT_LINK_INVALID` like iOS. */
  @JvmStatic external fun nativeRemoveLink(linkMapId: String, linkId: String)

  /** Throws NativeCodedException `SEGMENT_LINK_MAP_NOT_FOUND` when the map is gone. */
  @JvmStatic external fun nativeRequire(linkMapId: String)
  @JvmStatic external fun nativeGetCount(linkMapId: String): Int
  @JvmStatic external fun nativeRelease(linkMapId: String): Boolean
}