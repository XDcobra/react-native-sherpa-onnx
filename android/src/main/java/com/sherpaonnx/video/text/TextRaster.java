package com.sherpaonnx.video.text;

import android.graphics.Bitmap;
import android.graphics.BlurMaskFilter;
import android.graphics.Canvas;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RectF;
import android.graphics.Typeface;
import android.os.Build;
import android.text.Layout;
import android.text.StaticLayout;
import android.text.TextDirectionHeuristics;
import android.text.TextPaint;

import java.io.File;
import java.nio.ByteBuffer;
import java.util.ArrayList;

/**
 * The Android text engine of the compositor's text stage (E26): lays text out
 * with {@link StaticLayout} (the platform's minikin / HarfBuzz stack: bidi
 * reordering, shaping, font fallback, colour emoji) and draws the layers with
 * {@link Canvas} into premultiplied RGBA bitmaps.
 *
 * <p>Native code calls {@link #run} by name through JNI (kept by the consumer
 * ProGuard rules). It is Java rather than Kotlin so that device tests can load
 * it into a plain {@code app_process}. Mirrors {@code CoreTextRasterizer.mm}:
 * the same request gives the same geometry and the same layers.
 *
 * <p>Parameter layout of {@code p} (doubles): 0 weight, 1 italic, 2 sizePx,
 * 3 align (0 left, 1 centre, 2 right), 4 maxWidthPx, 5..8 fill rgba,
 * 9 strokePx, 10..13 stroke rgba, 14 hasShadow, 15 dx, 16 dy, 17 blur,
 * 18..21 shadow rgba, 22 hasBox, 23..26 box rgba, 27 boxPad, 28 boxRadius,
 * 29 hasHighlightColor, 30..33 highlight rgba, 34 hasHighlightBox,
 * 35..38 highlight box rgba, 39 highlightPad, 40 highlightRadius, 41 bleed.
 */
public final class TextRaster {
  private TextRaster() {}

  /** What {@link #run} returns; native code reads the fields. */
  public static final class Out {
    public String error;
    public int width;
    public int height;
    /** x, y, w, h of the outer block. */
    public float[] block = new float[4];
    /** Per line: start, end, x, y, w, h, baseline. */
    public float[] lines = new float[0];
    /** Per rectangle: word index, x, y, w, h. */
    public float[] wordRects = new float[0];
    public boolean rtl;
    /** Back, WordBox, Text, Highlight: premultiplied RGBA8, null when not made. */
    public byte[][] layers = new byte[4][];
  }

  private static int argb(double[] p, int i) {
    return argb(p[i], p[i + 1], p[i + 2], p[i + 3]);
  }

  private static int argb(double r, double g, double b, double a) {
    int ia = (int) Math.round(Math.max(0, Math.min(1, a)) * 255);
    int ir = (int) Math.round(Math.max(0, Math.min(1, r)) * 255);
    int ig = (int) Math.round(Math.max(0, Math.min(1, g)) * 255);
    int ib = (int) Math.round(Math.max(0, Math.min(1, b)) * 255);
    return (ia << 24) | (ir << 16) | (ig << 8) | ib;
  }

  private static Typeface typeface(String family, String file, int weight, boolean italic)
      throws Exception {
    if (file != null && !file.isEmpty()) {
      File f = new File(file);
      if (!f.canRead()) {
        throw new IllegalArgumentException("the font file cannot be read: " + file);
      }
      try {
        return Typeface.createFromFile(f);
      } catch (RuntimeException e) {
        throw new IllegalArgumentException("the font file cannot be read: " + file);
      }
    }
    Typeface base = Typeface.create(family == null || family.isEmpty() ? "sans-serif" : family,
        Typeface.NORMAL);
    if (Build.VERSION.SDK_INT >= 28) {
      return Typeface.create(base, weight, italic);
    }
    int style = (weight >= 600 ? Typeface.BOLD : Typeface.NORMAL) | (italic ? Typeface.ITALIC : 0);
    return Typeface.create(base, style);
  }

  private static StaticLayout build(CharSequence text, TextPaint paint, int width,
      Layout.Alignment align) {
    StaticLayout.Builder b =
        StaticLayout.Builder.obtain(text, 0, text.length(), paint, Math.max(1, width))
            .setAlignment(align)
            .setIncludePad(false)
            .setBreakStrategy(android.text.Layout.BREAK_STRATEGY_SIMPLE)
            .setHyphenationFrequency(android.text.Layout.HYPHENATION_FREQUENCY_NONE)
            .setTextDirection(TextDirectionHeuristics.FIRSTSTRONG_LTR);
    return b.build();
  }

  /**
   * Lays the text out and, with {@code render}, draws the layers.
   *
   * @param words {@code [utf16Start0, utf16End0, utf16Start1, ...]} UTF-16 ranges
   */
  public static Out run(String text, String family, String file, double[] p, int[] words,
      boolean render) {
    Out out = new Out();
    try {
      runInner(out, text, family, file, p, words, render);
    } catch (IllegalArgumentException e) {
      out.error = e.getMessage();
    } catch (Throwable t) {
      out.error = "text engine: " + t;
    }
    return out;
  }

  private static void runInner(Out out, String text, String family, String file, double[] p,
      int[] words, boolean render) throws Exception {
    final int weight = (int) p[0];
    final boolean italic = p[1] != 0;
    final double sizePx = p[2];
    final int alignCode = (int) p[3];
    final double maxWidthPx = p[4];
    final double strokePx = p[9];
    final boolean hasShadow = p[14] != 0;
    final boolean hasBox = p[22] != 0;
    final double boxPad = p[27];
    final boolean hasHlColor = p[29] != 0;
    final boolean hasHlBox = p[34] != 0;
    final double hlPad = p[39];
    final int bleed = (int) p[41];
    final double pad = hasBox ? boxPad : 0.0;
    final boolean separateBox = hasBox && hasHlBox;

    TextPaint paint = new TextPaint(Paint.ANTI_ALIAS_FLAG | Paint.SUBPIXEL_TEXT_FLAG);
    paint.setTypeface(typeface(family, file, weight, italic));
    paint.setTextSize((float) sizePx);

    // First pass: how wide is the widest line at the wrap width.
    final int wrap = (int) Math.max(sizePx, Math.floor(maxWidthPx - 2.0 * pad));
    StaticLayout probe = build(text, paint, wrap, Layout.Alignment.ALIGN_NORMAL);
    double maxLine = 0;
    for (int i = 0; i < probe.getLineCount(); i++) {
      maxLine = Math.max(maxLine, probe.getLineMax(i));
    }
    final int textW = (int) Math.ceil(maxLine);
    final boolean rtl = probe.getParagraphDirection(0) == Layout.DIR_RIGHT_TO_LEFT;
    // Absolute left / right whatever the paragraph direction.
    Layout.Alignment align;
    if (alignCode == 1) {
      align = Layout.Alignment.ALIGN_CENTER;
    } else if (alignCode == 0) {
      align = rtl ? Layout.Alignment.ALIGN_OPPOSITE : Layout.Alignment.ALIGN_NORMAL;
    } else {
      align = rtl ? Layout.Alignment.ALIGN_NORMAL : Layout.Alignment.ALIGN_OPPOSITE;
    }
    final StaticLayout layout = build(text, paint, textW, align);

    final int lines = layout.getLineCount();
    final double blockW = Math.ceil(textW + 2.0 * pad);
    final double blockH = Math.ceil(layout.getHeight() + 2.0 * pad);
    out.width = (int) blockW + 2 * bleed;
    out.height = (int) blockH + 2 * bleed;
    out.rtl = rtl;
    out.block = new float[] {bleed, bleed, (float) blockW, (float) blockH};
    final float ox = (float) (bleed + pad);
    final float oy = (float) (bleed + pad);

    out.lines = new float[lines * 7];
    for (int i = 0; i < lines; i++) {
      float left = layout.getLineLeft(i);
      float right = layout.getLineRight(i);
      int k = i * 7;
      out.lines[k] = layout.getLineStart(i);
      out.lines[k + 1] = layout.getLineEnd(i);
      out.lines[k + 2] = ox + left;
      out.lines[k + 3] = oy + layout.getLineTop(i);
      out.lines[k + 4] = right - left;
      out.lines[k + 5] = layout.getLineBottom(i) - layout.getLineTop(i);
      out.lines[k + 6] = oy + layout.getLineBaseline(i);
    }

    ArrayList<Float> rects = new ArrayList<>();
    for (int w = 0; w < words.length / 2; w++) {
      int s = words[w * 2];
      int e = words[w * 2 + 1];
      for (int i = 0; i < lines; i++) {
        int ls = layout.getLineStart(i);
        int le = layout.getLineEnd(i);
        int rs = Math.max(s, ls);
        int re = Math.min(e, le);
        if (re <= rs) continue;
        float x0 = layout.getPrimaryHorizontal(rs);
        float x1 = re >= le ? layout.getLineRight(i) : layout.getPrimaryHorizontal(re);
        if (re >= le && layout.getParagraphDirection(i) == Layout.DIR_RIGHT_TO_LEFT) {
          x1 = layout.getLineLeft(i);
        }
        // A trailing white space or newline inside the line range is not part of the word.
        if (re >= le) {
          int last = re;
          while (last > rs && Character.isWhitespace(text.charAt(last - 1))) last--;
          if (last < re) {
            x1 = layout.getPrimaryHorizontal(last);
          }
        }
        float lo = Math.min(x0, x1);
        float hi = Math.max(x0, x1);
        rects.add((float) w);
        rects.add(ox + lo);
        rects.add(oy + layout.getLineTop(i));
        rects.add(hi - lo);
        rects.add((float) (layout.getLineBottom(i) - layout.getLineTop(i)));
      }
    }
    out.wordRects = new float[rects.size()];
    for (int i = 0; i < rects.size(); i++) out.wordRects[i] = rects.get(i);

    if (!render) return;
    if ((long) out.width * out.height > 64L * 1024 * 1024) {
      throw new IllegalArgumentException("the text block is too large");
    }

    final int fill = argb(p, 5);
    final int stroke = argb(p, 10);
    final double boxRadius = p[28];
    final RectF blockRect = new RectF(bleed, bleed, (float) (bleed + blockW), (float) (bleed + blockH));

    if (separateBox) {
      Bitmap bmp = Bitmap.createBitmap(out.width, out.height, Bitmap.Config.ARGB_8888);
      Canvas c = new Canvas(bmp);
      drawBox(c, blockRect, argb(p, 23), (float) boxRadius);
      out.layers[0] = bytes(bmp);
      bmp.recycle();
    }
    if (hasHlBox) {
      Bitmap bmp = Bitmap.createBitmap(out.width, out.height, Bitmap.Config.ARGB_8888);
      Canvas c = new Canvas(bmp);
      int color = argb(p, 35);
      for (int i = 0; i + 4 < out.wordRects.length; i += 5) {
        float x = out.wordRects[i + 1];
        float y = out.wordRects[i + 2];
        float w = out.wordRects[i + 3];
        float h = out.wordRects[i + 4];
        drawBox(c, new RectF((float) (x - hlPad), (float) (y - hlPad), (float) (x + w + hlPad),
            (float) (y + h + hlPad)), color, (float) p[40]);
      }
      out.layers[1] = bytes(bmp);
      bmp.recycle();
    }
    {
      Bitmap bmp = Bitmap.createBitmap(out.width, out.height, Bitmap.Config.ARGB_8888);
      Canvas c = new Canvas(bmp);
      if (hasBox && !separateBox) drawBox(c, blockRect, argb(p, 23), (float) boxRadius);
      paintText(c, layout, paint, ox, oy, fill, strokePx, stroke, hasShadow ? p : null,
          out.width, out.height);
      out.layers[2] = bytes(bmp);
      bmp.recycle();
    }
    if (hasHlColor) {
      Bitmap bmp = Bitmap.createBitmap(out.width, out.height, Bitmap.Config.ARGB_8888);
      Canvas c = new Canvas(bmp);
      paintText(c, layout, paint, ox, oy, argb(p, 30), strokePx, stroke, null, out.width,
          out.height);
      out.layers[3] = bytes(bmp);
      bmp.recycle();
    }
  }

  private static void drawBox(Canvas c, RectF r, int color, float radius) {
    Paint bp = new Paint(Paint.ANTI_ALIAS_FLAG);
    bp.setStyle(Paint.Style.FILL);
    bp.setColor(color);
    float rad = Math.max(0f, Math.min(radius, Math.min(r.width(), r.height()) / 2f));
    if (rad <= 0f) {
      c.drawRect(r, bp);
    } else {
      Path path = new Path();
      path.addRoundRect(r, rad, rad, Path.Direction.CW);
      c.drawPath(path, bp);
    }
  }

  /** Stroke (outside the glyph) then fill; with a shadow, one shadow for the group. */
  private static void paintText(Canvas c, StaticLayout layout, TextPaint paint, float ox, float oy,
      int fill, double strokePx, int stroke, double[] shadow, int w, int h) {
    Bitmap group = null;
    Canvas target = c;
    if (shadow != null) {
      group = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888);
      target = new Canvas(group);
    }
    target.save();
    target.translate(ox, oy);
    if (strokePx > 0) {
      paint.setStyle(Paint.Style.STROKE);
      paint.setStrokeWidth((float) (strokePx * 2.0));
      paint.setStrokeJoin(Paint.Join.ROUND);
      paint.setStrokeCap(Paint.Cap.ROUND);
      paint.setColor(stroke);
      layout.draw(target);
    }
    paint.setStyle(Paint.Style.FILL);
    paint.setColor(fill);
    layout.draw(target);
    target.restore();
    if (shadow != null) {
      double sigma = shadow[17];
      Paint sp = new Paint(Paint.ANTI_ALIAS_FLAG);
      sp.setColor(argb(shadow, 18));
      int[] unused = new int[2];
      int[] offset = new int[2];
      Bitmap alpha;
      if (sigma > 0.1) {
        // Skia: sigma = 0.57735 * radius + 0.5.
        float radius = (float) Math.max(0.5, (sigma - 0.5) / 0.57735);
        Paint bp = new Paint();
        bp.setMaskFilter(new BlurMaskFilter(radius, BlurMaskFilter.Blur.NORMAL));
        int[] off = new int[2];
        alpha = group.extractAlpha(bp, off);
        offset = off;
      } else {
        alpha = group.extractAlpha();
      }
      c.drawBitmap(alpha, (float) shadow[15] + offset[0], (float) shadow[16] + offset[1], sp);
      alpha.recycle();
      c.drawBitmap(group, 0f, 0f, null);
      group.recycle();
    }
  }

  private static byte[] bytes(Bitmap bmp) {
    ByteBuffer buf = ByteBuffer.allocate(bmp.getByteCount());
    bmp.copyPixelsToBuffer(buf);
    return buf.array();
  }
}
