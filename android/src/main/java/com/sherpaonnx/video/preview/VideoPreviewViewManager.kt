package com.sherpaonnx.video.preview

import com.facebook.react.module.annotations.ReactModule
import com.facebook.react.uimanager.SimpleViewManager
import com.facebook.react.uimanager.ThemedReactContext
import com.facebook.react.uimanager.ViewManagerDelegate
import com.facebook.react.viewmanagers.SherpaVideoPreviewViewManagerDelegate
import com.facebook.react.viewmanagers.SherpaVideoPreviewViewManagerInterface

@ReactModule(name = VideoPreviewViewManager.REACT_CLASS)
class VideoPreviewViewManager :
  SimpleViewManager<VideoPreviewView>(),
  SherpaVideoPreviewViewManagerInterface<VideoPreviewView> {
  private val delegate = SherpaVideoPreviewViewManagerDelegate(this)

  override fun getDelegate(): ViewManagerDelegate<VideoPreviewView> = delegate

  override fun getName(): String = REACT_CLASS

  override fun createViewInstance(reactContext: ThemedReactContext): VideoPreviewView {
    VideoPreviewService.ensure(reactContext)
    return VideoPreviewView(reactContext, useTexture = false)
  }

  override fun setPlayerId(view: VideoPreviewView, playerId: String?) {
    view.setPlayerId(playerId?.takeIf { it.isNotEmpty() })
  }

  override fun setResizeMode(view: VideoPreviewView, resizeMode: String?) {
    view.setResizeMode(resizeMode)
  }

  companion object {
    const val REACT_CLASS = "SherpaVideoPreviewView"
  }
}
