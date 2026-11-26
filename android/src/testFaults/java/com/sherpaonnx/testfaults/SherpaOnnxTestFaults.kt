package com.sherpaonnx.testfaults

import com.facebook.react.ReactPackage
import com.facebook.react.bridge.NativeModule
import com.facebook.react.bridge.Promise
import com.facebook.react.bridge.ReactApplicationContext
import com.facebook.react.bridge.ReactContextBaseJavaModule
import com.facebook.react.bridge.ReactMethod
import com.facebook.react.uimanager.ViewManager
import com.sherpaonnx.video.preview.VideoPreviewService

// Fault injection for the example app's device checks. This source set and its
// JNI function are compiled only with the gradle property
// sherpaOnnxTestFaults=true: a consumer build has no such module.

internal object SherpaOnnxTestFaultsNative {
  init {
    System.loadLibrary("sherpaonnx")
  }

  /** False when there is no such player. */
  external fun nativeFailAudioOutput(playerId: String, afterMs: Double): Boolean
}

class SherpaOnnxPreviewTestFaultsModule(reactContext: ReactApplicationContext) :
  ReactContextBaseJavaModule(reactContext) {

  override fun getName(): String = NAME

  /**
   * The player's sound output reports a failure `afterMs` from now, as a dead
   * output does (`audioUnavailable` `outputFailed`, the picture goes on).
   */
  @ReactMethod
  fun failAudioOutput(playerId: String, afterMs: Double, promise: Promise) {
    try {
      VideoPreviewService.ensure(reactApplicationContext)
      if (SherpaOnnxTestFaultsNative.nativeFailAudioOutput(playerId, afterMs)) {
        promise.resolve(null)
      } else {
        promise.reject("VIDEO_PREVIEW_NOT_FOUND", "player not found")
      }
    } catch (e: Exception) {
      promise.reject("VIDEO_PREVIEW_INVALID_STATE", e.message, e)
    }
  }

  companion object {
    const val NAME = "SherpaOnnxPreviewTestFaults"
  }
}

class SherpaOnnxTestFaultsPackage : ReactPackage {
  override fun createNativeModules(reactContext: ReactApplicationContext): List<NativeModule> =
    listOf(SherpaOnnxPreviewTestFaultsModule(reactContext))

  override fun createViewManagers(reactContext: ReactApplicationContext): List<ViewManager<*, *>> =
    emptyList()
}
