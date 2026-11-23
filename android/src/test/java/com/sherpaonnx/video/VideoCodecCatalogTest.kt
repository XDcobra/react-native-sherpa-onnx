package com.sherpaonnx.video

import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class VideoCodecCatalogTest {
  @Test
  fun secureSuffixIsSecure() {
    assertTrue(isSecureCodec("c2.mtk.avc.decoder.secure", false))
    assertTrue(isSecureCodec("OMX.qcom.video.decoder.avc.secure", false))
    assertTrue(isSecureCodec("c2.qti.hevc.decoder.SECURE", false))
  }

  @Test
  fun requiredSecurePlaybackFeatureIsSecure() {
    assertTrue(isSecureCodec("vendor.weird.decoder", true))
  }

  @Test
  fun ordinaryCodecsAreNotSecure() {
    assertFalse(isSecureCodec("c2.mtk.avc.decoder", false))
    assertFalse(isSecureCodec("c2.mtk.hevc.encoder", false))
    assertFalse(isSecureCodec("OMX.google.h264.decoder", false))
    assertFalse(isSecureCodec("c2.android.avc.decoder", false))
  }
}
