package com.sherpaonnx.audiomix

import com.sherpaonnx.video.preview.VideoPreviewAudioTrack

/** JNI for the native audio mixer (android/src/main/cpp/jni/video/sherpa-onnx-audiomix-jni.cpp). */
internal object AudioMixNative {
  init {
    System.loadLibrary("sherpaonnx")
  }

  /** Every call returns a JSON object; failures carry `errorCode` and `message`. */
  external fun nativeCreate(numbers: DoubleArray, strings: Array<String>, spoolDir: String): String

  external fun nativeUpdate(mixerId: String, numbers: DoubleArray, strings: Array<String>): String

  external fun nativeRenderToBuffer(mixerId: String, fromUs: Long, toUs: Long, spoolDir: String): String

  external fun nativeMeasure(mixerId: String, ranges: LongArray): String

  external fun nativeStatus(mixerId: String): String

  external fun nativeHasPlayer(mixerId: String): Boolean

  external fun nativeOpenPlayer(mixerId: String, track: VideoPreviewAudioTrack): String

  external fun nativeCommand(mixerId: String, command: String, arg: Double): String

  external fun nativeAttachPreview(mixerId: String, playerId: String): String

  external fun nativeRelease(mixerId: String): String
}
