package com.sherpaonnx.video.gpu;

import android.graphics.SurfaceTexture;
import android.os.Handler;
import android.os.HandlerThread;
import android.view.Surface;

/**
 * One decoder's output into the GPU compositor (G3): a SurfaceTexture on an
 * external OES texture that native code created on its GL thread. The decoder
 * renders one buffer at a time into {@link #surface()}; native code waits for
 * it ({@link #awaitFrame}) and latches it ({@link #update}) on the GL thread.
 *
 * <p>{@code onFrameAvailable} arrives on a looper thread of its own, never on
 * the GL thread, so the wait cannot deadlock. A second buffer rendered before
 * the latch would replace the first, which is why native code renders the next
 * one only after the previous frame was latched and released.
 *
 * <p>Written in Java on purpose: native code calls it by name through JNI (kept
 * by the consumer ProGuard rules), and the device tests load it into a plain
 * {@code app_process} without the Kotlin runtime.
 */
public final class DecoderSurfaceTexture implements SurfaceTexture.OnFrameAvailableListener {
  private final HandlerThread thread;
  private final SurfaceTexture texture;
  private final Surface surface;
  private final Object lock = new Object();
  private final float[] matrix = new float[16];
  private long available;
  private long consumed;

  /** Created on the GL thread with the context current; {@code texName} is a GL_TEXTURE_EXTERNAL_OES name. */
  public DecoderSurfaceTexture(int texName) {
    thread = new HandlerThread("sherpa-st-" + texName);
    thread.start();
    texture = new SurfaceTexture(texName);
    texture.setOnFrameAvailableListener(this, new Handler(thread.getLooper()));
    surface = new Surface(texture);
  }

  @Override
  public void onFrameAvailable(SurfaceTexture st) {
    synchronized (lock) {
      available++;
      lock.notifyAll();
    }
  }

  /** The decoder's output surface. */
  public Surface surface() {
    return surface;
  }

  /** The SurfaceTexture itself (for {@code ASurfaceTexture_fromSurfaceTexture}). */
  public SurfaceTexture surfaceTexture() {
    return texture;
  }

  /** True when a rendered buffer arrived within {@code timeoutMs}; consumes one arrival. */
  public boolean awaitFrame(long timeoutMs) {
    final long deadline = System.nanoTime() + timeoutMs * 1_000_000L;
    synchronized (lock) {
      while (available <= consumed) {
        final long leftMs = (deadline - System.nanoTime()) / 1_000_000L;
        if (leftMs <= 0) {
          return false;
        }
        try {
          lock.wait(leftMs);
        } catch (InterruptedException e) {
          Thread.currentThread().interrupt();
          return false;
        }
      }
      consumed++;
      return true;
    }
  }

  /** Arrivals not yet consumed (0 when the decoder rendered nothing new). */
  public long pending() {
    synchronized (lock) {
      return available - consumed;
    }
  }

  /** {@code updateTexImage} on the calling (GL) thread; returns the frame's timestamp in ns. */
  public long update() {
    texture.updateTexImage();
    return texture.getTimestamp();
  }

  /** The latched frame's transform matrix (column-major). */
  public float[] transform() {
    texture.getTransformMatrix(matrix);
    return matrix;
  }

  /** Called on the GL thread before the GL context goes away. */
  public void release() {
    surface.release();
    texture.release();
    thread.quitSafely();
  }
}
