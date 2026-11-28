package com.sherpaonnx.video.image;

import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ColorSpace;
import android.graphics.ImageDecoder;
import android.graphics.Matrix;
import android.media.ExifInterface;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.os.Build;
import android.util.Range;
import android.util.Size;

import java.io.File;
import java.util.List;

/**
 * The platform side of the compositor's layers (E24), called by native code
 * through JNI (kept by the consumer ProGuard rules; Java so that device tests
 * can load it into a plain {@code app_process}).
 *
 * <ul>
 *   <li>{@link #decodeImage}: an image file as a premultiplied ARGB_8888 sRGB
 *       bitmap with its EXIF orientation applied, at most {@code maxSide} on its
 *       longer side. {@link ImageDecoder} on API 28+ (it applies the
 *       orientation); {@link BitmapFactory} with {@link ExifInterface} below.
 *       Native code locks the bitmap's pixels and uploads them as a texture.
 *   <li>{@link #decodeCapacity}: what the platform says its best hardware
 *       decoder of a codec does at a size, for the decoder budget.
 * </ul>
 */
public final class LayerMedia {
  private LayerMedia() {}

  /** "ImageDecoder" or "BitmapFactory": the decoder {@link #decodeImage} uses here. */
  public static String imageDecoderName() {
    return Build.VERSION.SDK_INT >= 28 ? "ImageDecoder" : "BitmapFactory";
  }

  public static Bitmap decodeImage(String path, int maxSide) throws Exception {
    Bitmap bmp;
    if (Build.VERSION.SDK_INT >= 28) {
      bmp = decodeWithImageDecoder(path, maxSide);
    } else {
      bmp = decodeWithBitmapFactory(path, maxSide);
    }
    if (bmp == null) throw new IllegalArgumentException("cannot decode " + path);
    if (bmp.getConfig() != Bitmap.Config.ARGB_8888) {
      Bitmap copy = bmp.copy(Bitmap.Config.ARGB_8888, false);
      bmp.recycle();
      bmp = copy;
    }
    return bmp;
  }

  private static Bitmap decodeWithImageDecoder(String path, int maxSide) throws Exception {
    ImageDecoder.Source src = ImageDecoder.createSource(new File(path));
    return ImageDecoder.decodeBitmap(
        src,
        (decoder, info, source) -> {
          decoder.setAllocator(ImageDecoder.ALLOCATOR_SOFTWARE);
          decoder.setUnpremultipliedRequired(false);
          decoder.setTargetColorSpace(ColorSpace.get(ColorSpace.Named.SRGB));
          // The size is the upright size (the decoder applies the orientation).
          Size s = info.getSize();
          int longest = Math.max(s.getWidth(), s.getHeight());
          if (maxSide > 0 && longest > maxSide) {
            double k = (double) maxSide / longest;
            decoder.setTargetSize(
                Math.max(1, (int) Math.round(s.getWidth() * k)),
                Math.max(1, (int) Math.round(s.getHeight() * k)));
          }
        });
  }

  private static Bitmap decodeWithBitmapFactory(String path, int maxSide) throws Exception {
    BitmapFactory.Options bounds = new BitmapFactory.Options();
    bounds.inJustDecodeBounds = true;
    BitmapFactory.decodeFile(path, bounds);
    if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return null;
    int longest = Math.max(bounds.outWidth, bounds.outHeight);
    BitmapFactory.Options opts = new BitmapFactory.Options();
    opts.inPreferredConfig = Bitmap.Config.ARGB_8888;
    opts.inSampleSize = 1;
    while (maxSide > 0 && longest / (opts.inSampleSize * 2) >= maxSide) opts.inSampleSize *= 2;
    Bitmap raw = BitmapFactory.decodeFile(path, opts);
    if (raw == null) return null;
    int orientation = ExifInterface.ORIENTATION_NORMAL;
    try {
      orientation =
          new ExifInterface(path)
              .getAttributeInt(ExifInterface.TAG_ORIENTATION, ExifInterface.ORIENTATION_NORMAL);
    } catch (Exception ignored) {
      // Not every format carries EXIF.
    }
    Matrix m = new Matrix();
    switch (orientation) {
      case ExifInterface.ORIENTATION_FLIP_HORIZONTAL:
        m.postScale(-1, 1);
        break;
      case ExifInterface.ORIENTATION_ROTATE_180:
        m.postRotate(180);
        break;
      case ExifInterface.ORIENTATION_FLIP_VERTICAL:
        m.postScale(1, -1);
        break;
      case ExifInterface.ORIENTATION_TRANSPOSE:
        m.postRotate(90);
        m.postScale(-1, 1);
        break;
      case ExifInterface.ORIENTATION_ROTATE_90:
        m.postRotate(90);
        break;
      case ExifInterface.ORIENTATION_TRANSVERSE:
        m.postRotate(-90);
        m.postScale(-1, 1);
        break;
      case ExifInterface.ORIENTATION_ROTATE_270:
        m.postRotate(-90);
        break;
      default:
        break;
    }
    int w = raw.getWidth();
    int h = raw.getHeight();
    int upright = Math.max(w, h);
    if (maxSide > 0 && upright > maxSide) {
      float k = (float) maxSide / upright;
      m.postScale(k, k);
    }
    if (m.isIdentity()) return raw;
    Bitmap out = Bitmap.createBitmap(raw, 0, 0, w, h, m, true);
    if (out != raw) raw.recycle();
    return out;
  }

  /**
   * The best hardware decoder of {@code mime} that takes {@code width} x
   * {@code height}: {@code {present, instances, fps, source}} with {@code fps}
   * the frame rate it sustains at that size and {@code source} 0 = the
   * vendor's measured rates ({@code getAchievableFrameRatesFor}), 1 = the
   * performance points, 2 = the declared block rate
   * ({@code getSupportedFrameRatesFor}); {@code present} 0 when there is none.
   */
  public static double[] decodeCapacity(String mime, int width, int height, double fps) {
    double[] best = {0, 0, 0, 0};
    MediaCodecInfo[] infos = new MediaCodecList(MediaCodecList.REGULAR_CODECS).getCodecInfos();
    for (MediaCodecInfo info : infos) {
      if (info.isEncoder() || !isHardware(info)) continue;
      String[] types = info.getSupportedTypes();
      boolean takes = false;
      for (String t : types) takes |= t.equalsIgnoreCase(mime);
      if (!takes) continue;
      if (info.getName().endsWith(".secure")) continue;
      try {
        MediaCodecInfo.CodecCapabilities caps = info.getCapabilitiesForType(mime);
        MediaCodecInfo.VideoCapabilities vc = caps.getVideoCapabilities();
        if (vc == null || !vc.isSizeSupported(width, height)) continue;
        double rate = 0;
        double source = 2;
        try {
          Range<Double> achievable = vc.getAchievableFrameRatesFor(width, height);
          if (achievable != null && achievable.getLower() > 0) {
            rate = achievable.getLower();
            source = 0;
          }
        } catch (Exception ignored) {
          // No measured rates for this size.
        }
        if (rate <= 0 && Build.VERSION.SDK_INT >= 29) {
          List<MediaCodecInfo.VideoCapabilities.PerformancePoint> points =
              vc.getSupportedPerformancePoints();
          if (points != null) {
            for (int f : new int[] {24, 25, 30, 48, 50, 60, 90, 120, 240}) {
              MediaCodecInfo.VideoCapabilities.PerformancePoint p =
                  new MediaCodecInfo.VideoCapabilities.PerformancePoint(width, height, f);
              for (MediaCodecInfo.VideoCapabilities.PerformancePoint q : points) {
                if (q.covers(p)) {
                  rate = Math.max(rate, f);
                  source = 1;
                }
              }
            }
          }
        }
        if (rate <= 0) {
          Range<Double> declared = vc.getSupportedFrameRatesFor(width, height);
          if (declared != null) {
            rate = declared.getUpper();
            source = 2;
          }
        }
        int instances = Build.VERSION.SDK_INT >= 23 ? caps.getMaxSupportedInstances() : 1;
        if (rate > best[2]) {
          best[0] = 1;
          best[1] = instances;
          best[2] = rate;
          best[3] = source;
        }
      } catch (Exception ignored) {
        // A codec that cannot describe itself is skipped.
      }
    }
    return best;
  }

  private static boolean isHardware(MediaCodecInfo info) {
    if (Build.VERSION.SDK_INT >= 29) {
      return info.isHardwareAccelerated() && !info.isSoftwareOnly();
    }
    String n = info.getName().toLowerCase();
    return !(n.startsWith("omx.google.") || n.startsWith("c2.android.") || n.contains(".sw."));
  }
}
