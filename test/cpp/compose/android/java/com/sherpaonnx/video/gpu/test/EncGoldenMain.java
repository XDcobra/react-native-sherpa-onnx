package com.sherpaonnx.video.gpu.test;

import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.os.Build;
import java.util.ArrayList;

/**
 * Runner of the encoder-output goldens (G4) in a plain app_process: decoder ->
 * SurfaceTexture -> compositor -> encoder input Surface (or readback) -> file,
 * without an app or Metro:
 *
 * <pre>
 *   CLASSPATH=dir/enc_golden.dex app_process dir com.sherpaonnx.video.gpu.test.EncGoldenMain dir [gtest args]
 * </pre>
 *
 * Lists the video codecs for the native side (name, MIME, encoder, hardware,
 * size range, profiles, FEATURE_HdrEditing), loads libyuv.so and
 * libcompose_enc_golden.so from {@code dir} and runs the gtest suite. The exit
 * code is the suite's.
 */
public final class EncGoldenMain {
  private static native int run(String dir, String[] codecs, String[] gtestArgs);

  public static void main(String[] args) {
    final String dir = args[0];
    final String[] gtest = new String[args.length - 1];
    System.arraycopy(args, 1, gtest, 0, gtest.length);
    System.load(dir + "/libyuv.so");
    System.load(dir + "/libcompose_enc_golden.so");
    final ArrayList<String> codecs = new ArrayList<>();
    final String[] mimes = {"video/avc", "video/hevc", "video/x-vnd.on2.vp9"};
    for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos()) {
      for (String mime : mimes) {
        boolean supports = false;
        for (String t : info.getSupportedTypes()) supports |= t.equalsIgnoreCase(mime);
        if (!supports) continue;
        try {
          MediaCodecInfo.CodecCapabilities caps = info.getCapabilitiesForType(mime);
          if (info.getName().toLowerCase().endsWith(".secure")
              || (!info.isEncoder()
                  && caps.isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback))) {
            continue;
          }
          MediaCodecInfo.VideoCapabilities vc = caps.getVideoCapabilities();
          StringBuilder profiles = new StringBuilder();
          for (MediaCodecInfo.CodecProfileLevel pl : caps.profileLevels) {
            if (profiles.length() > 0) profiles.append(',');
            profiles.append(pl.profile);
          }
          boolean hdrEditing = false;
          if (info.isEncoder() && Build.VERSION.SDK_INT >= 33) {
            hdrEditing = caps.isFeatureSupported(MediaCodecInfo.CodecCapabilities.FEATURE_HdrEditing);
          }
          boolean hw = Build.VERSION.SDK_INT >= 29 ? info.isHardwareAccelerated()
              : !info.getName().startsWith("OMX.google.") && !info.getName().startsWith("c2.android.");
          codecs.add(info.getName() + "|" + mime + "|" + (info.isEncoder() ? 1 : 0) + "|" + (hw ? 1 : 0)
              + "|" + vc.getSupportedWidths().getLower() + "|" + vc.getSupportedWidths().getUpper()
              + "|" + vc.getSupportedHeights().getLower() + "|" + vc.getSupportedHeights().getUpper()
              + "|" + (hdrEditing ? 1 : 0) + "|" + profiles);
        } catch (RuntimeException e) {
          System.out.println("CODEC " + info.getName() + " caps failed: " + e);
        }
      }
    }
    final int rc = run(dir, codecs.toArray(new String[0]), gtest);
    System.out.flush();
    System.exit(rc);
  }
}
