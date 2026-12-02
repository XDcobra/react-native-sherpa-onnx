package com.sherpaonnx.video.preview

import android.content.Context
import android.graphics.Matrix
import android.graphics.SurfaceTexture
import android.hardware.display.DisplayManager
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
  // SurfaceView only: the window region over a new surface stays closed (what is under the
  // view shows) until the player has shown a frame on it, or a short timeout passed.
  private var pendingDrawFinished: Runnable? = null
  private var drawWaitStartMs = 0L
  private val drawWaitFrame = object : Choreographer.FrameCallback {
    override fun doFrame(frameTimeNanos: Long) {
      val done = pendingDrawFinished ?: return
      val id = playerId
      val shown = id != null && VideoPreviewService.framesSinceAttach(id) > 0
      if (shown || id == null || SystemClock.uptimeMillis() - drawWaitStartMs >= FIRST_FRAME_WAIT_MS) {
        if (shown && !drawWaitShown) {
          // The frame is on its way to the display; open the region one vsync later.
          drawWaitShown = true
          Choreographer.getInstance().postFrameCallback(this)
          return
        }
        pendingDrawFinished = null
        drawWaitShown = false
        done.run()
      } else {
        Choreographer.getInstance().postFrameCallback(this)
      }
    }
  }
  private var drawWaitShown = false
  private val surfaceView: SurfaceView?
  private val textureView: TextureView?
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
    if (useTexture) {
      surfaceView = null
      val tv = TextureView(context)
      textureView = tv
      tv.surfaceTextureListener = object : TextureView.SurfaceTextureListener {
        override fun onSurfaceTextureAvailable(st: SurfaceTexture, width: Int, height: Int) {
          attach(Surface(st))
        }
        override fun onSurfaceTextureSizeChanged(st: SurfaceTexture, width: Int, height: Int) {
          layoutChild()
        }
        override fun onSurfaceTextureDestroyed(st: SurfaceTexture): Boolean {
          detach()
          return true
        }
        override fun onSurfaceTextureUpdated(st: SurfaceTexture) {}
      }
      addView(tv, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
    } else {
      textureView = null
      val sv = SurfaceView(context)
      surfaceView = sv
      sv.holder.addCallback(object : SurfaceHolder.Callback2 {
        override fun surfaceCreated(holder: SurfaceHolder) {
          attach(holder.surface)
        }
        override fun surfaceChanged(holder: SurfaceHolder, format: Int, width: Int, height: Int) {
          layoutChild()
        }
        override fun surfaceDestroyed(holder: SurfaceHolder) {
          finishDrawWait()
          detach()
        }
        override fun surfaceRedrawNeeded(holder: SurfaceHolder) {}
        override fun surfaceRedrawNeededAsync(holder: SurfaceHolder, drawingFinished: Runnable) {
          // A SurfaceView opens its region of the window once this finishes. Until the
          // player has shown a frame on the new surface (a new view, a view back from the
          // background), the region would show an empty, black surface.
          finishDrawWait()
          if (playerId == null) {
            drawingFinished.run()
            return
          }
          pendingDrawFinished = drawingFinished
          drawWaitShown = false
          drawWaitStartMs = SystemClock.uptimeMillis()
          Choreographer.getInstance().postFrameCallback(drawWaitFrame)
        }
      })
      addView(sv, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT, Gravity.CENTER))
    }
    displayManager?.registerDisplayListener(displayListener, handler)
  }

  fun setPlayerId(id: String?) {
    if (playerId == id) return
    if (playerId != null) {
      VideoPreviewService.detachSurface(playerId!!)
    }
    playerId = id
    // A player swapped on a mounted view lays out at its own picture's aspect.
    if (updateVideoSize()) layoutChild()
    surface?.let { s ->
      if (id != null) VideoPreviewService.attachSurface(id, s, refreshHz())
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
    finishDrawWait()
    super.onDetachedFromWindow()
    displayManager?.unregisterDisplayListener(displayListener)
    detach()
  }

  private fun attach(s: Surface) {
    surface = s
    val id = playerId ?: return
    VideoPreviewService.ensure(context)
    VideoPreviewService.attachSurface(id, s, refreshHz())
    Log.i(TAG, "surface attach player=$id refresh=${refreshHz()}")
  }

  private fun finishDrawWait() {
    val done = pendingDrawFinished ?: return
    pendingDrawFinished = null
    drawWaitShown = false
    Choreographer.getInstance().removeFrameCallback(drawWaitFrame)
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
