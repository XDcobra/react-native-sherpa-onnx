package com.sherpaonnx.video.gpu.test;

import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import java.util.ArrayList;

/**
 * Runner of the SurfaceTexture golden tests (G3) in a plain app_process, so
 * the tests get a JVM (SurfaceTexture, its looper) without an app or Metro:
 *
 * <pre>
 *   CLASSPATH=dir/st_golden.dex app_process dir com.sherpaonnx.video.gpu.test.StGoldenMain dir [gtest args]
 * </pre>
 *
 * Lists the video decoders (name, MIME, size range, profiles) for the native
 * side, loads libyuv.so and libcompose_st_golden.so from {@code dir} and runs
 * the gtest suite there. The exit code is the suite's.
 */
public final class StGoldenMain {
  private static native int run(String dir, String[] decoders, String[] gtestArgs);

  public static void main(String[] args) {
    final String dir = args[0];
    final String[] gtest = new String[args.length - 1];
    System.arraycopy(args, 1, gtest, 0, gtest.length);
    System.load(dir + "/libyuv.so");
    System.load(dir + "/libcompose_st_golden.so");
    final ArrayList<String> decoders = new ArrayList<>();
    final String[] mimes = {"video/avc", "video/hevc", "video/x-vnd.on2.vp9"};
    for (MediaCodecInfo info : new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos()) {
      if (info.isEncoder()) continue;
      for (String mime : mimes) {
        boolean supports = false;
        for (String t : info.getSupportedTypes()) supports |= t.equalsIgnoreCase(mime);
        if (!supports) continue;
        try {
          MediaCodecInfo.CodecCapabilities caps = info.getCapabilitiesForType(mime);
          if (caps.isFeatureRequired(MediaCodecInfo.CodecCapabilities.FEATURE_SecurePlayback)
              || info.getName().toLowerCase().endsWith(".secure")) {
            continue;
          }
          MediaCodecInfo.VideoCapabilities vc = caps.getVideoCapabilities();
          StringBuilder profiles = new StringBuilder();
          for (MediaCodecInfo.CodecProfileLevel pl : caps.profileLevels) {
            if (profiles.length() > 0) profiles.append(',');
            profiles.append(pl.profile);
          }
          decoders.add(info.getName() + "|" + mime + "|" + vc.getSupportedWidths().getLower() + "|"
              + vc.getSupportedWidths().getUpper() + "|" + vc.getSupportedHeights().getLower()
              + "|" + vc.getSupportedHeights().getUpper() + "|" + profiles);
        } catch (RuntimeException e) {
          System.out.println("DECODER " + info.getName() + " caps failed: " + e);
        }
      }
    }
    final int rc = run(dir, decoders.toArray(new String[0]), gtest);
    System.out.flush();
    System.exit(rc);
  }
}
