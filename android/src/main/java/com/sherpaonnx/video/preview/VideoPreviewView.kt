package com.sherpaonnx.video.preview

import android.content.Context
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.hardware.display.DisplayManager
import android.os.Build
import android.os.SystemClock
import android.util.Log
import android.view.Choreographer
import android.view.Gravity
import android.view.Surface
import android.view.SurfaceHolder
import android.view.SurfaceView
import android.view.TextureView
import android.view.View
import android.widget.FrameLayout
import com.facebook.react.uimanager.ThemedReactContext

class VideoPreviewView(
  context: ThemedReactContext,
  private val useTexture: Boolean,
) : FrameLayout(context) {
  private var playerId: String? = null
  private var resizeMode: String = "contain"
  // The picture's size: the canvas of the player (E23), asked from native code
  // when a player is set. Until it is known the view fills its bounds.
  private var videoW = 0
  private var videoH = 0
  private var surface: Surface? = null
  // SurfaceView only: a new surface shows an empty black region until the player has put a
  // frame on it. The region stays transparent (alpha 0) until the player has shown a frame
  // on the new surface, or a short timeout passed. The window's draw report is held for the
  // same time (`pendingDrawFinished`): that is what keeps a window that is not on screen yet
  // (the app back from the background) closed; for a window that already is on screen (a
  // screen popped back to) only the alpha hides the region.
  private var pendingDrawFinished: Runnable? = null
  private var revealing = false
  private var revealShown = false
  private var revealStartMs = 0L
  private val revealFrame = object : Choreographer.FrameCallback {
    override fun doFrame(frameTimeNanos: Long) {
      if (!revealing) return
      val id = playerId
      val shown = id != null && VideoPreviewService.framesSinceAttach(id) > 0
      if (id == null || SystemClock.uptimeMillis() - revealStartMs >= FIRST_FRAME_WAIT_MS ||
        (shown && revealShown)
      ) {
        finishReveal()
        return
      }
      // The frame is on its way to the display; open the region one vsync later.
      if (shown) revealShown = true
      Choreographer.getInstance().postFrameCallback(this)
    }
  }
  // The picture child. A real player change replaces it (see [setPlayerId]); callbacks of a
  // replaced child are ignored.
  private var surfaceView: SurfaceView? = null
  private var textureView: TextureView? = null
  private val displayManager = context.getSystemService(Context.DISPLAY_SERVICE) as? DisplayManager
  private val displayListener = object : DisplayManager.DisplayListener {
    override fun onDisplayAdded(displayId: Int) {}
    override fun onDisplayRemoved(displayId: Int) {}
    override fun onDisplayChanged(displayId: Int) {
      val id = playerId ?: return
      VideoPreviewService.setRefreshRate(id, refreshHz())
    }
  }

  init {
    clipChildren = true
    createChild()
    displayManager?.registerDisplayListener(displayListener, handler)
  }

  /** Makes the SurfaceView / TextureView that shows the picture; a new one has no picture. */
  private fun createChild() {
    if (useTexture) {
      val tv = TextureView(context)
      textureView = tv
      tv.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
        override fun onSurfaceTextureAvailable(st: SurfaceTexture, width: Int, height: Int) {
          if (tv !== textureView) return
          attach(Surface(st))
        }
        override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) {
          if (tv !== textureView) return
          layoutChild()
        }
        override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
          if (tv === textureView) detach()
          return true
        }
        override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}
      }
      addView(tv, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
    } else {
      val sv = SurfaceView(context)
      surfaceView = sv
      sv.holder.addCallback(object : SurfaceHolder.Callback2 {
        override fun surfaceCreated(holder: SurfaceHolder) {
          if (sv !== surfaceView) return
          attach(holder.surface)
        }
        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
          if (sv !== surfaceView) return
          layoutChild()
        }
        override fun surfaceDestroyed(holder: SurfaceHolder) {
          if (sv !== surfaceView) return
          finishReveal()
          detach()
        }
        override fun surfaceRedrawNeeded(holder: SurfaceHolder) {}
        override fun surfaceRedrawNeededAsync(holder: SurfaceHolder, drawingFinished: Runnable) {
          if (sv !== surfaceView) {
            drawingFinished.run()
            return
          }
          pendingDrawFinished?.run()
          pendingDrawFinished = null
          if (revealing) {
            pendingDrawFinished = drawingFinished
          } else {
            drawingFinished.run()
          }
        }
      })
      addView(sv, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
    }
  }

  /**
   * A surface keeps the last picture its producer put on it. After a real player change the old
   * clip's picture must not stay (the new player may never show one: decoder unavailable, error),
   * so the picture child is replaced by a fresh one, which is empty like a new view.
   */
  private fun replaceChild() {
    finishReveal()
    surfaceView?.let { removeView(it) }
    textureView?.let { removeView(it) }
    surfaceView = null
    textureView = null
    // The Surface of a TextureView is ours; a SurfaceView's belongs to its holder.
    if (useTexture) surface?.release()
    surface = null
    createChild()
  }

  fun setPlayerId(id: String?) {
    if (playerId == id) return
    val old = playerId
    if (old != null) {
      // The old player gives the surface back (its decoder / EGL surface closes) before the
      // picture child is replaced; the old player itself may live on.
      VideoPreviewService.detachSurface(old)
      replaceChild()
    }
    playerId = id
    // A player swapped on a mounted view lays out at its own picture's aspect.
    updateVideoSize()
    // A replaced child is not laid out until this: the view's own layout pass is not repeated.
    layoutChild()
    surface?.let { s ->
      if (id != null) {
        hideUntilFirstFrame()
        VideoPreviewService.attachSurface(id, s, refreshHz())
      }
    }
  }

  fun setResizeMode(mode: String?) {
    resizeMode = mode?.lowercase() ?: "contain"
    layoutChild()
  }

  override fun onLayout(changed: Boolean, left: Int, top: Int, right: Int, bottom: Int) {
    super.onLayout(changed, left, top, right, bottom)
    layoutChild()
  }

  override fun onDetachedFromWindow() {
    finishReveal()
    super.onDetachedFromWindow()
    displayManager?.unregisterDisplayListener(displayListener)
    detach()
  }

  private fun attach(s: Surface) {
    surface = s
    val id = playerId ?: return
    VideoPreviewService.ensure(context)
    hideUntilFirstFrame()
    VideoPreviewService.attachSurface(id, s, refreshHz())
    Log.i(TAG, "surface attach player=$id refresh=${refreshHz()}")
  }

  /** SurfaceView: keeps the region transparent until the player shows a frame on the new surface. */
  private fun hideUntilFirstFrame() {
    val sv = surfaceView ?: return
    // Before API 29 a SurfaceView does not reliably apply its alpha to the surface content:
    // there only the draw hold below stays (a window not on screen yet), nothing is hidden.
    if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) sv.alpha = 0f
    revealing = true
    revealShown = false
    revealStartMs = SystemClock.uptimeMillis()
    Choreographer.getInstance().removeFrameCallback(revealFrame)
    Choreographer.getInstance().postFrameCallback(revealFrame)
  }

  private fun finishReveal() {
    Choreographer.getInstance().removeFrameCallback(revealFrame)
    revealing = false
    revealShown = false
    surfaceView?.alpha = 1f
    val done = pendingDrawFinished ?: return
    pendingDrawFinished = null
    done.run()
  }

  private fun detach() {
    val id = playerId
    if (id != null) VideoPreviewService.detachSurface(id)
    surface = null
  }

  private fun refreshHz(): Double {
    val d = display ?: return 60.0
    val r = d.refreshRate
    return if (r > 1f) r.toDouble() else 60.0
  }

  /** Takes the picture's size (the player's canvas) for the layout; true when it changed. */
  private fun updateVideoSize(): Boolean {
    val id = playerId
    val size = if (id != null) VideoPreviewService.videoSize(id) else null
    val w = size?.getOrNull(0) ?: 0
    val h = size?.getOrNull(1) ?: 0
    if (w == videoW && h == videoH) return false
    videoW = w
    videoH = h
    return true
  }

  private fun layoutChild() {
    val child: View = (surfaceView ?: textureView) ?: return
    val vw = width
    val vh = height
    if (vw <= 0 || vh <= 0) return
    // The size can arrive after the first layout (a live buffer's first frame).
    if (videoW <= 0 || videoH <= 0) updateVideoSize()
    if (videoW <= 0 || videoH <= 0) {
      child.layout(0, 0, vw, vh)
      return
    }
    val ar = videoW.toFloat() / videoH.toFloat().coerceAtLeast(1f)
    when (resizeMode) {
      "stretch" -> {
        child.layout(0, 0, vw, vh)
        if (useTexture) textureView?.setTransform(Matrix())
      }
      "cover" -> {
        var cw = vw
        var ch = (vw / ar).toInt()
        if (ch < vh) {
          ch = vh
          cw = (vh * ar).toInt()
        }
        val l = (vw - cw) / 2
        val t = (vh - ch) / 2
        child.layout(l, t, l + cw, t + ch)
      }
      else -> {
        var cw = vw
        var ch = (vw / ar).toInt()
        if (ch > vh) {
          ch = vh
          cw = (vh * ar).toInt()
        }
        val l = (vw - cw) / 2
        val t = (vh - ch) / 2
        child.layout(l, t, l + cw, t + ch)
      }
    }
  }

  companion object {
    private const val TAG = "SherpaOnnx:video.preview"
    // Upper bound for keeping a new SurfaceView region closed (a first frame takes about 0.1 s).
    private const val FIRST_FRAME_WAIT_MS = 400L
  }
}
