package com.sherpaonnx

import org.junit.Assume.assumeTrue

/**
 * Some SDK classes are thin handles over the shared C++ registries (JNI). The JNI library only
 * exists for Android ABIs, so those tests cannot run on the plain JVM. They are skipped there;
 * the same registry behavior is covered by the host C++ tests under `test/cpp`.
 */
object NativeLibrarySupport {
  private val available: Boolean by lazy {
    try {
      System.loadLibrary("sherpaonnx")
      true
    } catch (_: UnsatisfiedLinkError) {
      false
    }
  }

  fun assumeNativeLibrary() {
    assumeTrue("sherpaonnx JNI library is not loadable on the JVM; covered by test/cpp", available)
  }
}
