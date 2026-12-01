package com.sherpaonnx.image

import com.facebook.react.module.annotations.ReactModule
import com.facebook.react.uimanager.SimpleViewManager
import com.facebook.react.uimanager.ThemedReactContext
import com.facebook.react.uimanager.ViewManagerDelegate
import com.facebook.react.viewmanagers.SherpaImageBufferFrameViewManagerDelegate
import com.facebook.react.viewmanagers.SherpaImageBufferFrameViewManagerInterface

@ReactModule(name = OfflineImageBufferFrameViewManager.REACT_CLASS)
class OfflineImageBufferFrameViewManager :
  SimpleViewManager<OfflineImageBufferFrameView>(),
  SherpaImageBufferFrameViewManagerInterface<OfflineImageBufferFrameView> {
  private val delegate = SherpaImageBufferFrameViewManagerDelegate(this)

  override fun getDelegate(): ViewManagerDelegate<OfflineImageBufferFrameView> = delegate

  override fun getName(): String = REACT_CLASS

  override fun createViewInstance(reactContext: ThemedReactContext): OfflineImageBufferFrameView {
    return OfflineImageBufferFrameView(reactContext)
  }

  override fun setBufferId(view: OfflineImageBufferFrameView, bufferId: String?) {
    view.setBufferId(bufferId?.takeIf { it.isNotEmpty() })
  }

  override fun setFrameIndex(view: OfflineImageBufferFrameView, frameIndex: Int) {
    view.setFrameIndex(frameIndex)
  }

  override fun setMaxSide(view: OfflineImageBufferFrameView, maxSide: Int) {
    view.setMaxSide(maxSide)
  }

  override fun setResizeMode(view: OfflineImageBufferFrameView, resizeMode: String?) {
    view.setResizeMode(resizeMode)
  }

  companion object {
    const val REACT_CLASS = "SherpaImageBufferFrameView"
  }
}
