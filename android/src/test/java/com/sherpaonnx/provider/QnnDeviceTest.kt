package com.sherpaonnx.provider

import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertNull
import org.junit.Assert.assertThrows
import org.junit.Assert.assertTrue
import org.junit.Test

class QnnDeviceTest {

  @Test
  fun parseFacts_readsTheNativeJson() {
    val f = QnnDevice.parseFacts(
      """{"platform":"android","androidApi":34,"socManufacturer":"QTI","socModel":"SM8650","soc":"SM8650","htpArch":"V75","isQualcomm":true,"reason":"ok","simulated":false}"""
    )
    assertEquals("android", f.platform)
    assertEquals(34, f.androidApi)
    assertEquals("QTI", f.socManufacturer)
    assertEquals("SM8650", f.socModel)
    assertEquals("SM8650", f.soc)
    assertEquals("V75", f.htpArch)
    assertTrue(f.isQualcomm)
    assertEquals("ok", f.reason)
    assertFalse(f.simulated)
  }

  @Test
  fun parseFacts_nullAndEmptyAreAbsent() {
    val f = QnnDevice.parseFacts(
      """{"platform":"android","androidApi":30,"socManufacturer":null,"socModel":"","soc":null,"htpArch":null,"isQualcomm":false,"reason":"soc_unknown","simulated":true}"""
    )
    assertNull(f.socManufacturer)
    assertNull(f.socModel)
    assertNull(f.soc)
    assertNull(f.htpArch)
    assertFalse(f.isQualcomm)
    assertEquals("soc_unknown", f.reason)
    assertTrue(f.simulated)
  }

  @Test
  fun parseFacts_refusesNothing() {
    assertThrows(IllegalStateException::class.java) { QnnDevice.parseFacts(null) }
  }
}

class QnnRuntimeTest {

  @Test
  fun parse_readsAProbeResult() {
    val r = QnnRuntime.parse("""{"ok":false,"reason":"library_missing","message":"no lib","simulated":false}""")
    assertFalse(r.ok)
    assertEquals("library_missing", r.reason)
    assertEquals("no lib", r.message)
    assertNull(r.buildId)
    assertNull(r.backendLoaded)
    assertFalse(r.simulated)
  }

  @Test
  fun parse_readsAPrepareResult() {
    val r = QnnRuntime.parse(
      """{"ok":true,"reason":"ok","adspLibraryPath":"/a;/dsp","backendLoaded":true,"systemLoaded":false,"simulated":true}"""
    )
    assertTrue(r.ok)
    assertEquals("/a;/dsp", r.adspLibraryPath)
    assertEquals(true, r.backendLoaded)
    assertEquals(false, r.systemLoaded)
    assertTrue(r.simulated)
  }

  @Test
  fun parse_refusesNothing() {
    assertThrows(IllegalStateException::class.java) { QnnRuntime.parse(null) }
  }

  @Test
  fun prepareDirectoriesAreValidated() {
    for (key in listOf("libDir", "skelDir")) {
      assertNull(QnnRuntime.directoryOrNull(key, null))
      assertEquals("/data/qnn", QnnRuntime.directoryOrNull(key, " /data/qnn "))
      for (bad in listOf(" ", "relative", "/a;/b", "/a\n/b", "/a\r", "/a\u0000/b", "/a/../b", "/a/.. ")) {
        assertThrows(IllegalArgumentException::class.java) { QnnRuntime.directoryOrNull(key, bad) }
      }
    }
  }

  @Test
  fun prepareRejectsDirectoryConflictsButReturnsMissingLibraryResults() {
    val conflict = assertThrows(IllegalArgumentException::class.java) {
      QnnRuntime.parsePrepare("""{"ok":false,"reason":"invalid_request","message":"Already loaded"}""")
    }
    assertEquals("Already loaded", conflict.message)
    val missing = QnnRuntime.parsePrepare("""{"ok":false,"reason":"system_library_missing"}""")
    assertFalse(missing.ok)
    assertEquals("system_library_missing", missing.reason)
  }
}
